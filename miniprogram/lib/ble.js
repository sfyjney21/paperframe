const {
  CONTROL_MESSAGE, PHOTO_MESSAGE, REPLY_MESSAGE, HEADER, Decoder,
  encodeRecord, jsonRecord, readJson, crc32, view,
} = require('./protocol')
const { FRAME_SIZE } = require('./epaper')
const { uploadLan } = require('./lan')

const SERVICE = '7d889e92-b19c-4334-a0ec-4c25f02187f4'
const UPLINK = '7d889e93-b19c-4334-a0ec-4c25f02187f4'
const DOWNLINK = '7d889e94-b19c-4334-a0ec-4c25f02187f4'
const DEVICE_PREFIX = 'PaperFrame'
const same = (uuid, expected) => typeof uuid === 'string' && uuid.toLowerCase() === expected
const delay = ms => new Promise(resolve => setTimeout(resolve, ms))

function invoke(api, name, args = {}) {
  return new Promise((resolve, reject) => {
    if (typeof api[name] !== 'function') {
      reject(new Error('当前微信缺少接口 ' + name))
      return
    }
    api[name]({ ...args, success: resolve, fail: reject })
  })
}

function userError(error) {
  switch (error && error.errCode) {
    case 10001:
    case 10009: return '请打开手机蓝牙，并允许微信使用蓝牙'
    case 10003: return '蓝牙连接失败，请靠近墨水屏重试'
    case 10006: return '设备已断开，请重新连接'
    case 10012: return '蓝牙连接超时，请靠近设备重试'
    default: return (error && (error.message || error.errMsg)) || '操作失败，请重试'
  }
}

class DisplayLink {
  constructor(api, events) {
    this.api = api
    this.events = events
    this.requestId = 0
    this.decoder = new Decoder()
    this.tail = Promise.resolve()
    this.found = ({ devices = [] }) => {
      for (const device of devices) {
        if ((device.advertisServiceUUIDs || []).some(id => same(id, SERVICE)) ||
            [device.name, device.localName].some(name => name && name.startsWith(DEVICE_PREFIX))) {
          this.events.found(device)
        }
      }
    }
    this.changed = event => {
      if (!event.connected && event.deviceId === this.session?.deviceId) {
        this.reset()
        this.events.disconnected()
      }
    }
    this.received = event => {
      if (event.deviceId !== this.session?.deviceId || !same(event.characteristicId, DOWNLINK)) return
      try {
        for (const record of this.decoder.push(new Uint8Array(event.value))) {
          if (record.kind === REPLY_MESSAGE && record.requestId === this.pending?.id) {
            this.settle(null, readJson(record.body))
          }
        }
      } catch (error) {
        this.failLink(error)
      }
    }
    api.onBluetoothDeviceFound(this.found)
    api.onBLEConnectionStateChange(this.changed)
    api.onBLECharacteristicValueChange(this.received)
  }

  async scan() {
    // Rebuild the native discovery session after loss of a device. A cached
    // peripheral may not otherwise trigger a new found event in WeChat.
    await invoke(this.api, 'closeBluetoothAdapter').catch(() => {})
    await invoke(this.api, 'openBluetoothAdapter', { mode: 'central' })
    await invoke(this.api, 'startBluetoothDevicesDiscovery', { allowDuplicatesKey: true })
    const snapshot = await invoke(this.api, 'getBluetoothDevices').catch(() => null)
    if (snapshot) this.found(snapshot)
  }

  async stopScan() {
    await invoke(this.api, 'stopBluetoothDevicesDiscovery').catch(() => {})
  }

  async connect(deviceId) {
    await this.stopScan()
    await this.disconnect()
    const session = { deviceId }
    this.session = session
    try {
      await invoke(this.api, 'createBLEConnection', { deviceId, timeout: 8000 })
      const { services } = await invoke(this.api, 'getBLEDeviceServices', { deviceId })
      const service = services.find(item => same(item.uuid, SERVICE))
      if (!service) throw new Error('未找到墨水屏控制服务，请检查设备固件')
      const target = { deviceId, serviceId: service.uuid }
      const { characteristics } = await invoke(this.api, 'getBLEDeviceCharacteristics', target)
      const uplink = characteristics.find(item => same(item.uuid, UPLINK) && item.properties.write)
      const downlink = characteristics.find(item => same(item.uuid, DOWNLINK) && item.properties.notify)
      if (!uplink || !downlink) throw new Error('设备蓝牙接口不完整')
      this.requireSession(session)
      if (this.api.getDeviceInfo?.().platform === 'android') {
        await invoke(this.api, 'setBLEMTU', { deviceId, mtu: 247 }).catch(() => {})
      }
      const negotiated = await invoke(this.api, 'getBLEMTU', { deviceId, writeType: 'write' }).catch(() => null)
      const mtu = Number(negotiated && negotiated.mtu)
      const writeBytes = Number.isInteger(mtu) && mtu >= 23 ? Math.min(mtu - 3, 244) : 20
      await invoke(this.api, 'notifyBLECharacteristicValueChange', {
        ...target, characteristicId: downlink.uuid, state: true,
      })
      await delay(200)
      this.requireSession(session)
      Object.assign(session, { target, uplink: uplink.uuid, writeBytes })
      const status = await this.request('status')
      if (status.version !== 1) throw new Error('设备协议版本不兼容')
      return status
    } catch (error) {
      if (this.session === session) await this.disconnect()
      throw error
    }
  }

  settle(error, reply) {
    const pending = this.pending
    if (!pending) return
    this.pending = null
    clearTimeout(pending.timer)
    if (error) pending.reject(error)
    else pending.resolve(reply)
  }

  reset(error = new Error('设备已断开，请重新连接')) {
    this.session = null
    this.decoder = new Decoder()
    this.settle(error)
  }

  async disconnect(error) {
    const id = this.session?.deviceId
    this.reset(error)
    if (id) await invoke(this.api, 'closeBLEConnection', { deviceId: id }).catch(() => {})
  }

  failLink(error) {
    this.disconnect(error)
    this.events.disconnected()
  }

  dispose() {
    this.disconnect()
    this.stopScan()
    this.api.offBluetoothDeviceFound?.(this.found)
    this.api.offBLEConnectionStateChange?.(this.changed)
    this.api.offBLECharacteristicValueChange?.(this.received)
  }

  requireSession(session) {
    if (!session || session !== this.session) throw new Error('设备已断开，请重新连接')
  }

  enqueue(build, timeout) {
    const session = this.session
    const task = this.tail.then(() => this.exchange(session, build, timeout))
    this.tail = task.catch(() => {})
    return task
  }

  request(action, values = {}, timeout) {
    return this.enqueue(id => jsonRecord(CONTROL_MESSAGE, id, { ...values, action }), timeout)
  }

  async exchange(session, build, timeout = 5000) {
    this.requireSession(session)
    if (!session.uplink) throw new Error('请先连接墨水屏')
    this.requestId = (this.requestId + 1) & 0xffff
    const record = build(this.requestId)
    let pending
    const result = new Promise((resolve, reject) => {
      pending = { id: this.requestId, resolve, reject }
      this.pending = pending
    })
    result.catch(() => {})
    try {
      for (let offset = 0; offset < record.length; offset += session.writeBytes) {
        this.requireSession(session)
        await invoke(this.api, 'writeBLECharacteristicValue', {
          ...session.target, characteristicId: session.uplink, writeType: 'write',
          value: record.slice(offset, offset + session.writeBytes).buffer,
        })
      }
    } catch (error) {
      if (this.session === session) this.failLink(error)
      throw error
    }
    if (this.pending === pending) {
      pending.timer = setTimeout(() => {
        this.failLink(new Error('设备未确认操作，请重新连接后查看状态'))
      }, timeout)
    }
    const reply = await result
    if (reply.ok !== true) throw new Error(String(reply.error || '设备拒绝了操作'))
    return reply.data || {}
  }

  async upload(pixels, slot, onProgress, isCancelled, onTransport = () => {}, show) {
    if (pixels.length !== FRAME_SIZE || ![0, 1, 2, 3].includes(slot)) {
      throw new Error('图片尺寸或相册槽位无效')
    }
    const session = this.session
    this.requireSession(session)
    const checksum = crc32(pixels)
    const params = { slot, size: pixels.length, checksum, format: 'indexed4-msb' }
    const supportsLan = typeof this.api.createTCPSocket === 'function'
    const start = await this.request('photo.start', supportsLan ? { ...params, transport: 'lan' } : params)
    let offset = start.offset
    const validateOffset = () => {
      if (!Number.isInteger(offset) || offset < 0 || offset > pixels.length) {
        throw new Error('设备返回的上传位置无效')
      }
    }
    validateOffset()
    let fallback = false
    if (supportsLan && start.lan) {
      onTransport('lan')
      try {
        offset = await uploadLan(this.api, start.lan, pixels, offset, onProgress, isCancelled)
      } catch (error) {
        this.requireSession(session)
        if (!isCancelled()) {
          await this.request('photo.lan.stop', {}, 6500)
          offset = (await this.request('photo.start', params)).offset
          validateOffset()
          fallback = true
        }
      }
    }
    if (offset < pixels.length && !isCancelled()) onTransport(fallback ? 'fallback' : 'ble')
    const size = Math.max(256, session.writeBytes - HEADER - 4)
    onProgress(offset)
    while (offset < pixels.length && !isCancelled()) {
      this.requireSession(session)
      const part = pixels.subarray(offset, offset + size)
      const body = new Uint8Array(4 + part.length)
      view(body).setUint32(0, offset, true)
      body.set(part, 4)
      const ack = await this.enqueue(id => encodeRecord(PHOTO_MESSAGE, id, body))
      if (ack.offset !== offset + part.length) throw new Error('设备确认的上传进度不一致')
      offset = ack.offset
      onProgress(offset)
    }
    if (isCancelled()) {
      this.requireSession(session)
      await this.request('photo.cancel')
      throw new Error('已取消传图')
    }
    this.requireSession(session)
    const completion = await this.request('photo.commit', { checksum, show }, 15000)
    if (completion.slot !== slot || completion.checksum !== checksum) {
      throw new Error('设备未确认照片已保存')
    }
    return completion
  }
}

module.exports = { DisplayLink, SERVICE, UPLINK, DOWNLINK, DEVICE_PREFIX, invoke, userError }
