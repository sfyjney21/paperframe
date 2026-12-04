const { DisplayLink, invoke, userError } = require('../../lib/ble')
const { wifiSettings, weatherLocation } = require('../../lib/protocol')
const { WIDTH, HEIGHT, CORNER_RADIUS, FRAME_SIZE, cropTransform, quantize } = require('../../lib/epaper')
const { photoDecoration, drawNote } = require('../../lib/composition')

const MODES = [
  { key: 'photo', label: '相框' },
  { key: 'weather', label: '天气' },
  { key: 'combined', label: '照片和天气' },
  { key: 'calendar', label: '日历' },
  { key: 'todo', label: '待办' },
]
const ROTATIONS = [0, 90, 180, 270]
const SLOTS = ['照片 1', '照片 2', '照片 3', '照片 4']
const CITIES = [
  ['北京', 39.9042, 116.4074], ['上海', 31.2304, 121.4737], ['广州', 23.1291, 113.2644],
  ['深圳', 22.5431, 114.0579], ['杭州', 30.2741, 120.1551], ['南京', 32.0603, 118.7969],
  ['武汉', 30.5928, 114.3055], ['成都', 30.5728, 104.0668], ['西安', 34.3416, 108.9398],
]
const DEFAULT_EDIT = {
  zoom: 100, panX: 0, panY: 0, turn: 0, angle: 0,
  brightness: 0, contrast: 0, saturation: 0, warmth: 0, levels: false,
  dither: 'ordered', space: 'standard', layout: 'full', caption: '', stamp: '', textSize: 38,
}
const EDIT_SLIDERS = [
  { key: 'brightness', label: '亮度', min: -40, max: 40 },
  { key: 'contrast', label: '对比度', min: -60, max: 60 },
  { key: 'saturation', label: '饱和度', min: -100, max: 80 },
  { key: 'warmth', label: '暖度', min: -45, max: 45 },
]
const PRESETS = [
  { label: '自然暖调', value: { brightness: 2, contrast: 8, saturation: 10, warmth: 12 } },
  { label: '浓郁暖色', value: { brightness: 2, contrast: 19, saturation: 30, warmth: 26, levels: true } },
  { label: '纯灰度', value: { saturation: -100, dither: 'floyd' } },
  { label: '原色直出', value: { dither: 'none' } },
]
const EDIT_OPTIONS = {
  dither: [['默认', 'ordered'], ['Floyd–Steinberg', 'floyd'], ['Stucki', 'stucki'], ['Jarvis', 'jarvis'],
    ['Burkes', 'burkes'], ['Sierra Lite', 'sierra'], ['Atkinson', 'atkinson'], ['Bayer 8×8', 'bayer8'], ['无抖动', 'none']],
  space: [['标准', 'standard'], ['线性光', 'linear'], ['sRGB', 'srgb']],
  layout: [['满版', 'full'], ['细白边', 'border'], ['拍立得', 'instant'], ['双联', 'diptych'], ['票根', 'ticket'], ['胶片', 'film']],
  stamp: [['无', ''], ['日期', 'date'], ['日期和时间', 'time']],
}
const NOTE_THEMES = [['朱红', 'red'], ['胶片黑', 'ink'], ['暖黄', 'yellow']]

function weatherVisual(code) {
  if (code === 0) return ['clear', '晴']
  if (code === 1 || code === 2) return ['partly', '晴间多云']
  if (code === 3) return ['cloudy', '阴天']
  if (code === 45 || code === 48) return ['fog', '有雾']
  if ((code >= 71 && code <= 77) || code === 85 || code === 86) return ['snow', '有雪']
  if (code >= 95) return ['storm', '雷雨']
  if (code >= 51 && code <= 82) return ['rain', '有雨']
  return ['pending', '当前气温']
}

Page({
  data: {
    previewRadius: `${CORNER_RADIUS / WIDTH * 100}% / ${CORNER_RADIUS / HEIGHT * 100}%`,
    tab: 'photo', devices: [], connected: false, scanning: false,
    busy: false, uploading: false, progress: 0, previewPath: '',
    display: {}, modes: MODES, rotations: ROTATIONS, slots: SLOTS, slot: 0,
    edit: DEFAULT_EDIT, editSliders: EDIT_SLIDERS,
    presets: PRESETS, options: Object.fromEntries(Object.entries(EDIT_OPTIONS)
      .map(([key, values]) => [key, values.map(pair => pair[0])])),
    editLabels: { dither: '默认', space: '标准', layout: '满版', stamp: '无' },
    creative: 'photo', editorTab: 'crop', noteTitle: '', noteContent: '', noteDirty: false,
    noteThemes: NOTE_THEMES.map(pair => pair[0]), noteTheme: 0,
    cities: CITIES.map(city => city[0]),
    ssid: '', password: '', latitude: '', longitude: '', notice: '',
    wifiForm: false, coordinateForm: false, weatherArt: 'pending',
    todoForm: false, todoUrl: '', todoToken: '',
  },

  onLoad() {
    this.outputs = {}
    this.link = new DisplayLink(wx, {
      found: device => {
        if (!this.data.scanning || this.data.devices.some(row => row.id === device.deviceId)) return
        const row = { id: device.deviceId, name: device.localName || device.name || '附近的墨水相框' }
        this.setData({ devices: [...this.data.devices, row] })
      },
      disconnected: () => {
        this.setData({ connected: false, display: {}, password: '', todoToken: '', notice: '设备已断开' })
      },
    })
  },

  onShow() {
    this.statusTimer = setInterval(() => {
      if (this.data.connected && !this.data.busy && !this.data.uploading) {
        this.readStatus().catch(error => this.showError(error))
      }
    }, 15000)
  },

  onHide() {
    clearInterval(this.statusTimer)
    this.stopScan()
  },

  onUnload() {
    clearInterval(this.statusTimer)
    clearTimeout(this.scanTimer)
    this.link.dispose()
  },

  showError(error) {
    this.setData({ notice: userError(error) })
  },

  async action(work) {
    if (this.data.busy || this.data.uploading) return
    this.setData({ busy: true, notice: '' })
    try {
      await work()
    } catch (error) {
      this.showError(error)
    } finally {
      this.setData({ busy: false })
    }
  },

  scan() {
    if (this.data.scanning) return this.stopScan()
    return this.action(async () => {
      this.setData({ scanning: true, devices: [] })
      try {
        await this.link.scan()
        this.scanTimer = setTimeout(() => {
          this.stopScan()
          if (!this.data.devices.length) {
            this.setData({ notice: '没有找到相框。请确认设备已通电并运行配套固件。' })
          }
        }, 10000)
      } catch (error) {
        this.setData({ scanning: false })
        throw error
      }
    })
  },

  stopScan() {
    clearTimeout(this.scanTimer)
    if (this.data.scanning) {
      this.setData({ scanning: false })
      return this.link.stopScan()
    }
  },

  connect(event) {
    const { id } = event.currentTarget.dataset
    return this.action(async () => {
      await this.stopScan()
      const display = await this.link.connect(id)
      const empty = display.photoSlots?.indexOf(false)
      const slot = empty >= 0 ? empty : [0, 1, 2, 3].includes(display.slot) ? display.slot : 0
      this.setData({ connected: true, devices: [], slot })
      this.applyStatus(display)
    })
  },

  disconnect() {
    return this.action(async () => {
      await this.link.disconnect()
      this.setData({ connected: false, display: {}, password: '', todoToken: '' })
    })
  },

  switchTab(event) {
    if (this.data.busy) return
    this.setData({ tab: event.currentTarget.dataset.tab })
  },

  input(event) {
    const field = event.currentTarget.dataset.field
    const value = { [field]: event.detail.value }
    if (field === 'latitude' || field === 'longitude') value.city = ''
    if (field === 'noteTitle' || field === 'noteContent') value.noteDirty = true
    this.setData(value)
  },

  applyStatus(display) {
    const weather = display.weather
    const updated = weather?.updatedAt ? new Date(weather.updatedAt * 1000) : null
    const timePart = value => String(value).padStart(2, '0')
    const [weatherArt, weatherCondition] = weatherVisual(weather?.code)
    this.setData({
      display,
      modes: display.todo ? MODES : MODES.filter(mode => mode.key !== 'todo'),
      weatherTime: updated ? timePart(updated.getHours()) + ':' + timePart(updated.getMinutes()) : '',
      weatherCondition,
      weatherArt: weather && !weather.stale ? weatherArt : 'pending',
      weatherDegrees: weather ? Math.round(weather.temperature) : '',
    })
  },

  async readStatus() {
    const status = await this.link.request('status')
    if (this.data.connected) this.applyStatus(status)
  },

  status() {
    return this.action(() => this.readStatus())
  },

  sendSetting(action, values, message) {
    return this.action(async () => {
      await this.link.request(action, values)
      this.setData({ notice: message })
      await this.readStatus()
    })
  },

  toggleTodoForm() {
    this.setData({ todoForm: !this.data.todoForm, todoToken: '' })
  },

  saveTodo() {
    return this.action(async () => {
      if (this.data.display.secure !== true) throw new Error('配对后才能保存待办同步设置')
      const url = this.data.todoUrl.trim()
      const token = this.data.todoToken.trim()
      if (!url.startsWith('https://') || url.length > 192 || !/^[A-Za-z0-9_-]{32,96}$/.test(token)) {
        throw new Error('请填写相框的 HTTPS 地址和连接密钥')
      }
      await this.link.request('todo.configure', { url, token })
      this.setData({ todoToken: '', todoForm: false, notice: '已保存，等待相框同步待办' })
      await this.readStatus()
    })
  },

  setMode(event) {
    const { mode } = event.currentTarget.dataset
    if (mode === 'todo' && this.data.display.todo !== 'ready') {
      return this.sendSetting('display.mode', { mode }, '已选择待办，有同步数据后会自动显示')
    }
    if (mode !== 'calendar') return this.sendSetting('display.mode', { mode }, '显示模式已保存，墨水屏正在刷新')
    return this.action(async () => {
      const now = new Date()
      await this.link.request('calendar.time', {
        unix: Math.floor(now.getTime() / 1000),
        utcOffsetMinutes: -now.getTimezoneOffset(),
      })
      await this.link.request('display.mode', { mode })
      this.setData({ notice: '日历已使用手机时区，墨水屏正在刷新' })
      await this.readStatus()
    })
  },

  rotate(event) {
    const degrees = ROTATIONS[Number(event.detail.value)]
    return this.sendSetting('display.rotation', { degrees }, '方向已保存')
  },

  nextPhoto() {
    return this.sendSetting('photo.next', {}, '已请求切换到下一张照片')
  },

  refresh() {
    return this.sendSetting('display.refresh', {}, '已请求刷新墨水屏')
  },

  saveWifi() {
    return this.action(async () => {
      if (this.data.display.secure !== true) throw new Error('完成设备配对后才能发送 Wi-Fi 密码')
      const network = wifiSettings(this.data.ssid, this.data.password)
      await this.link.request('network.join', network)
      this.setData({ password: '', notice: '配网已受理，稍等片刻可读取 Wi-Fi 状态' })
      await this.readStatus()
    })
  },

  saveLocation() {
    return this.action(async () => {
      const location = weatherLocation(this.data.latitude, this.data.longitude)
      await this.link.request('weather.location', location)
      this.setData({ notice: '天气位置已保存' })
      await this.readStatus()
    })
  },

  updateWeather() {
    return this.sendSetting('weather.update', {}, '已请求更新天气，稍等片刻可读取最新结果')
  },

  setWeatherForecast(event) {
    const enabled = event.detail.value
    return this.action(async () => {
      const previous = this.data.display.forecastEnabled
      this.setData({ 'display.forecastEnabled': enabled })
      try {
        await this.link.request('weather.forecast', { enabled })
      } catch (error) {
        this.setData({ 'display.forecastEnabled': previous })
        throw error
      }
      this.setData({ notice: enabled ? '已开启七天预报' : '已关闭七天预报' })
      await this.readStatus()
    })
  },

  chooseWeatherCity(event) {
    const [city, latitude, longitude] = CITIES[Number(event.detail.value)]
    this.setData({ city, latitude: String(latitude), longitude: String(longitude) })
  },

  toggleWifiForm() {
    this.setData({ wifiForm: !this.data.wifiForm })
  },

  toggleCoordinateForm() {
    this.setData({ coordinateForm: !this.data.coordinateForm })
  },

  chooseSlot(event) {
    this.setData({ slot: Number(event.detail.value) })
  },

  showGallerySlot(event) {
    const slot = Number(event.currentTarget.dataset.slot)
    return this.sendSetting('photo.select', { slot }, '已选择照片，墨水屏正在刷新')
  },

  removeGallerySlot(event) {
    const slot = Number(event.currentTarget.dataset.slot)
    return this.action(async () => {
      const confirm = await invoke(wx, 'showModal', { title: '删除照片', content: '删除设备图库中的' + SLOTS[slot] + '？' })
      if (!confirm.confirm) return
      await this.link.request('photo.remove', { slot })
      this.setData({ notice: '已从设备图库删除' })
      await this.readStatus()
    })
  },

  chooseCreative(event) {
    if (this.data.busy || this.data.uploading) return
    const creative = event.currentTarget.dataset.mode
    this.setData({ creative, previewPath: this.outputs[creative]?.path || '', progress: 0 })
  },

  chooseEditorTab(event) {
    if (this.data.busy || this.data.uploading) return
    this.setData({ editorTab: event.currentTarget.dataset.tab })
  },

  choosePhoto() {
    return this.action(async () => {
      let selection
      try {
        selection = await invoke(wx, 'chooseMedia', {
          count: 1, mediaType: ['image'], sourceType: ['album'], sizeType: ['compressed'],
        })
      } catch (error) {
        if (String(error?.errMsg).includes('cancel')) return
        throw error
      }
      const path = selection.tempFiles[0].tempFilePath
      await this.renderPhoto(path, { ...DEFAULT_EDIT, stampDate: Date.now() })
    })
  },

  async compositionCanvas() {
    const [entry, previewBox] = await new Promise(resolve => {
      const query = wx.createSelectorQuery()
      query.select('#imageCanvas').fields({ node: true })
      query.select('#photoPreview').boundingClientRect()
      query.exec(resolve)
    })
    const canvas = entry?.node
    if (!canvas) throw new Error('无法初始化图片画布，请更新微信后重试')
    this.previewBox = previewBox
    canvas.width = WIDTH
    canvas.height = HEIGHT
    return canvas
  },

  async saveComposition(canvas, rgba, quantized, kind) {
    const ctx = canvas.getContext('2d')
    rgba.data.set(quantized.preview)
    ctx.putImageData(rgba, 0, 0)
    const result = await invoke(wx, 'canvasToTempFilePath', { canvas, width: WIDTH, height: HEIGHT, destWidth: WIDTH, destHeight: HEIGHT, fileType: 'png' })
    this.outputs[kind] = { path: result.tempFilePath, packed: quantized.packed }
    this.setData({ previewPath: result.tempFilePath, progress: 0 })
  },

  async renderPhoto(path, edit) {
    const canvas = await this.compositionCanvas()
    let image = this.imageCache?.canvas === canvas && this.imageCache.path === path ? this.imageCache.image : null
    if (!image) {
      image = canvas.createImage()
      await new Promise((resolve, reject) => {
        image.onload = resolve
        image.onerror = () => reject(new Error('这张图片无法解码，请换一张试试'))
        image.src = path
      })
      this.imageCache = { canvas, path, image }
    }
    const ctx = canvas.getContext('2d')
    const angle = edit.angle + edit.turn
    const crop = cropTransform(image.width, image.height, { ...edit, angle })
    ctx.save()
    ctx.translate(crop.x, crop.y)
    ctx.rotate(angle * Math.PI / 180)
    ctx.drawImage(image, -crop.width / 2, -crop.height / 2, crop.width, crop.height)
    ctx.restore()
    let rgba = ctx.getImageData(0, 0, WIDTH, HEIGHT)
    let quantized = quantize(rgba.data, edit)
    if (edit.layout !== 'full' || edit.caption || edit.stamp) {
      rgba.data.set(quantized.preview)
      ctx.putImageData(rgba, 0, 0)
      photoDecoration(ctx, edit)
      rgba = ctx.getImageData(0, 0, WIDTH, HEIGHT)
      quantized = quantize(rgba.data, { dither: 'none' })
    }
    await this.saveComposition(canvas, rgba, quantized, 'photo')
    this.dragExtent = { x: crop.extentX, y: crop.extentY }
    this.sourcePhoto = path
    const editLabels = Object.fromEntries(Object.entries(EDIT_OPTIONS).map(([key, choices]) =>
      [key, choices.find(pair => pair[1] === edit[key])[0]]))
    this.setData({ edit, editLabels })
  },

  editPhoto(values) {
    if (!this.sourcePhoto) return
    return this.action(() => this.renderPhoto(this.sourcePhoto, { ...this.data.edit, ...values }))
  },

  adjustPhoto(event) {
    return this.editPhoto({ [event.currentTarget.dataset.key]: Number(event.detail.value) })
  },

  rotatePhoto() {
    return this.editPhoto({ turn: (this.data.edit.turn + 90) % 360, panX: 0, panY: 0 })
  },

  resetPhoto() {
    return this.editPhoto(DEFAULT_EDIT)
  },

  applyPreset(event) {
    const preset = PRESETS[Number(event.currentTarget.dataset.index)]
    const { brightness, contrast, saturation, warmth, levels, dither, space } = DEFAULT_EDIT
    return this.editPhoto({ brightness, contrast, saturation, warmth, levels, dither, space, ...preset.value })
  },

  setEditOption(event) {
    const key = event.currentTarget.dataset.key
    return this.editPhoto({ [key]: EDIT_OPTIONS[key][Number(event.detail.value)][1] })
  },

  toggleLevels(event) {
    return this.editPhoto({ levels: event.detail.value })
  },

  setCaption(event) {
    const caption = event.detail.value.trim()
    if (caption !== this.data.edit.caption) return this.editPhoto({ caption })
  },

  chooseNoteTheme(event) {
    this.setData({ noteTheme: Number(event.detail.value), noteDirty: true })
  },

  generateNote() {
    return this.action(async () => {
      const { noteTitle, noteContent, noteTheme } = this.data
      if (!noteTitle.trim() && !noteContent.trim()) throw new Error('先写一点便签内容')
      const canvas = await this.compositionCanvas()
      const ctx = canvas.getContext('2d')
      drawNote(ctx, { title: noteTitle.trim(), content: noteContent.trim(), theme: NOTE_THEMES[noteTheme][1] })
      const rgba = ctx.getImageData(0, 0, WIDTH, HEIGHT)
      await this.saveComposition(canvas, rgba, quantize(rgba.data, { dither: 'none' }), 'note')
      this.setData({ noteDirty: false })
    })
  },

  exportImage() {
    return this.action(async () => {
      const image = this.outputs[this.data.creative]
      if (!image) return
      await invoke(wx, 'saveImageToPhotosAlbum', { filePath: image.path })
      this.setData({ notice: '已保存到手机相册' })
    })
  },

  beginCrop(event) {
    if (this.data.creative !== 'photo' || !this.sourcePhoto || this.data.busy || this.data.uploading) return
    const touches = event.touches
    const distance = (first, second) => Math.hypot(first.clientX - second.clientX, first.clientY - second.clientY)
    this.cropTouch = touches.length === 2
      ? { gap: distance(...touches), distance } : { from: touches[0] }
  },

  endCrop(event) {
    const gesture = this.cropTouch
    this.cropTouch = null
    if (!gesture) return
    if (gesture.gap && gesture.current) {
      const zoom = Math.round(Math.min(300, Math.max(100, this.data.edit.zoom * gesture.current / gesture.gap)))
      if (zoom !== this.data.edit.zoom) return this.editPhoto({ zoom })
      return
    }
    const from = gesture.from
    const to = event.changedTouches[0]
    if (!from || !to || !this.previewBox || !this.dragExtent) return
    const shift = (previous, start, end, extent, displaySize, pixels) => extent > .01 && displaySize > 0
      ? Math.min(1, Math.max(-1, previous + (end - start) * pixels / (displaySize * extent))) : 0
    const { panX, panY } = this.data.edit
    const x = shift(panX, from.clientX, to.clientX, this.dragExtent.x, this.previewBox.width, WIDTH)
    const y = shift(panY, from.clientY, to.clientY, this.dragExtent.y, this.previewBox.height, HEIGHT)
    if (x !== panX || y !== panY) return this.editPhoto({ panX: x, panY: y })
  },

  cancelCrop() {
    this.cropTouch = null
  },

  holdCrop(event) {
    if (this.cropTouch?.gap && event.touches.length === 2)
      this.cropTouch.current = this.cropTouch.distance(...event.touches)
  },

  async upload(event) {
    const image = this.outputs[this.data.creative]
    if (!image || !this.data.connected || this.data.busy || this.data.uploading ||
        (this.data.creative === 'note' && this.data.noteDirty)) return
    const show = event.currentTarget.dataset.upload !== 'save'
    this.cancelled = false
    this.setData({ uploading: true, progress: 0, notice: '' })
    try {
      const shouldCancel = () => this.cancelled
      const result = await this.link.upload(image.packed, this.data.slot, sent => {
        const progress = Math.floor(sent * 100 / FRAME_SIZE)
        if (progress !== this.data.progress) this.setData({ progress })
      }, shouldCancel, transport => {
        const messages = {
          lan: '正在通过 Wi-Fi 传图',
          ble: '正在通过蓝牙传图',
          fallback: '局域网连接未建立，已改用蓝牙续传',
        }
        this.setData({ notice: messages[transport] })
      }, show)
      this.setData({ notice: show && result.showing ? '已保存，墨水屏正在刷新' : '已存入设备图库' })
      await this.readStatus()
    } catch (error) {
      this.showError(error)
    } finally {
      this.setData({ uploading: false })
    }
  },

  cancelUpload() {
    this.cancelled = true
  },
})
