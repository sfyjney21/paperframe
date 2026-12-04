const test = require('node:test')
const assert = require('node:assert/strict')
const { createDecipheriv } = require('node:crypto')
const {
  CONTROL_MESSAGE, PHOTO_MESSAGE, REPLY_MESSAGE, Decoder, jsonRecord,
  readJson, view, crc32, wifiSettings, weatherLocation,
} = require('../miniprogram/lib/protocol')
const { DisplayLink, SERVICE, UPLINK, DOWNLINK } = require('../miniprogram/lib/ble')
const { WIDTH, HEIGHT, FRAME_SIZE, PALETTE, quantize, cover, cropTransform } = require('../miniprogram/lib/epaper')

test('records accept fragmented and coalesced chunks', () => {
  const left = jsonRecord(CONTROL_MESSAGE, 17, { action: 'status' })
  const right = jsonRecord(REPLY_MESSAGE, 17, { ok: true, data: { message: '已连接' } })
  const bytes = Buffer.concat([left, right])
  const decoder = new Decoder()
  assert.deepEqual(decoder.push(bytes.subarray(0, 1)), [])
  assert.deepEqual(decoder.push(bytes.subarray(1, 9)), [])
  const [first, second] = decoder.push(bytes.subarray(9))
  assert.equal(first.requestId, 17)
  assert.equal(readJson(first.body).action, 'status')
  assert.equal(second.kind, REPLY_MESSAGE)
  assert.equal(readJson(second.body).data.message, '已连接')
  assert.throws(() => new Decoder().push(Uint8Array.of(255, 255, 1, 0, 0)), /协议/)
  assert.equal(crc32(Buffer.from('123456789')), 0xcbf43926)
})

test('settings validate UTF-8 byte lengths and geographic limits', () => {
  assert.deepEqual(wifiSettings('实验室', '12345678'), { ssid: '实验室', password: '12345678' })
  assert.deepEqual(wifiSettings('guest', ''), { ssid: 'guest', password: '' })
  assert.throws(() => wifiSettings('汉'.repeat(11), ''), /32/)
  assert.throws(() => wifiSettings('lab', '1234567'), /8/)
  assert.throws(() => wifiSettings('lab\n', '12345678'), /控制字符/)
  assert.deepEqual(weatherLocation('31.23', '121.47'), { latitude: 31.23, longitude: 121.47 })
  assert.throws(() => weatherLocation('', '120'), /有效/)
  assert.throws(() => weatherLocation('91', '120'), /有效/)
})

test('colors are packed from the high bits and the four corners are clipped', () => {
  const rgba = new Uint8ClampedArray(WIDTH * HEIGHT * 4)
  const first = WIDTH * Math.floor(HEIGHT / 2)
  for (const [pixel, color] of PALETTE.entries()) rgba.set([...color, 255], (first + pixel) * 4)
  const corners = [0, WIDTH - 1, WIDTH * (HEIGHT - 1), WIDTH * HEIGHT - 1]
  for (const pixel of corners) rgba.set([0, 0, 0, 255], pixel * 4)
  const { packed, preview } = quantize(rgba)
  assert.equal(packed.length, 105984)
  assert.equal(packed[first / 4], 0b00011011)
  assert.equal(packed[first / 4 + 1], 0b01010101)
  assert.deepEqual(Array.from(preview.subarray((first + 4) * 4, (first + 5) * 4)), [255, 255, 255, 255])
  for (const pixel of corners) {
    assert.equal((packed[pixel >> 2] >> (6 - 2 * (pixel & 3))) & 3, 1)
    assert.equal(preview[pixel * 4 + 3], 0)
  }
  assert.equal(preview[(WIDTH / 2) * 4 + 3], 255)
  assert.deepEqual(cover(768, 552), [0, 0, 768, 552])
  assert.deepEqual(cover(768, 1000), [0, 224, 768, 552])
})

test('editor keeps rotated and panned photos within the crop and sends the adjusted preview pixels', () => {
  const rotated = cropTransform(1200, 600, { angle: 90, zoom: 100, panX: 1, panY: -1 })
  assert.equal(rotated.height, WIDTH)
  assert.equal(rotated.x, WIDTH / 2)
  assert.equal(rotated.y + rotated.width / 2, HEIGHT)
  const zoomed = cropTransform(WIDTH, HEIGHT, { angle: 0, zoom: 200, panX: -1, panY: 1 })
  assert.equal(zoomed.x + zoomed.width / 2, WIDTH)
  assert.equal(zoomed.y - zoomed.height / 2, 0)
  const rgba = new Uint8ClampedArray(WIDTH * HEIGHT * 4)
  const center = WIDTH * (HEIGHT / 2) + WIDTH / 2
  rgba.set([230, 22, 20, 255], center * 4)
  const original = quantize(rgba)
  const adjusted = quantize(rgba, { saturation: -100, brightness: 40, contrast: -10 })
  assert.equal(original.packed[center / 4] >> 6, 3)
  const color = adjusted.packed[center / 4] >> 6
  assert(color === 0 || color === 1)
  assert.deepEqual([...adjusted.preview.subarray(center * 4, center * 4 + 3)], PALETTE[color])
  assert.equal(adjusted.preview[3], 0)
})

test('fine rotation covers the entire frame and a selectable dither changes the packed result', () => {
  const angle = 29
  const crop = cropTransform(800, 540, { angle, zoom: 120, panX: 1, panY: -.8 })
  const tilt = angle * Math.PI / 180
  for (const x of [0, WIDTH]) {
    for (const y of [0, HEIGHT]) {
      const dx = x - crop.x
      const dy = y - crop.y
      assert(Math.abs(dx * Math.cos(tilt) + dy * Math.sin(tilt)) <= crop.width / 2 + 1e-7)
      assert(Math.abs(-dx * Math.sin(tilt) + dy * Math.cos(tilt)) <= crop.height / 2 + 1e-7)
    }
  }
  const gray = new Uint8ClampedArray(WIDTH * HEIGHT * 4)
  for (let offset = 0; offset < gray.length; offset += 4) gray.set([136, 136, 136, 255], offset)
  const plain = quantize(gray, { saturation: -100, dither: 'none' })
  const dithered = quantize(gray, { saturation: -100, dither: 'floyd' })
  assert(plain.packed.every(byte => byte === 0x55))
  assert(dithered.packed.some(byte => byte !== 0x55))
  assert.equal(dithered.preview[3], 0)
})

class LinkFixture {
  constructor({ mtu, dropAfter, lan, failLanAfter }) {
    this.mtu = mtu
    this.dropAfter = dropAfter
    this.lan = lan
    this.failLanAfter = failLanAfter
    this.decoder = new Decoder()
    this.photo = Buffer.alloc(FRAME_SIZE)
    this.offset = 0
    this.committed = false
    this.calls = []
    this.discoverySteps = []
    this.cachedDevices = []
  }

  handlers() {
    const fixture = this
    return {
      onBluetoothDeviceFound(callback) { fixture.found = callback },
      onBLEConnectionStateChange(callback) { fixture.connection = callback },
      onBLECharacteristicValueChange(callback) { fixture.notification = callback },
      closeBluetoothAdapter({ success }) { fixture.discoverySteps.push('close'); success({}) },
      openBluetoothAdapter({ success }) { fixture.discoverySteps.push('open'); success({}) },
      startBluetoothDevicesDiscovery({ allowDuplicatesKey, success }) {
        assert.equal(allowDuplicatesKey, true)
        fixture.discoverySteps.push('discover')
        success({})
      },
      getBluetoothDevices({ success }) { success({ devices: fixture.cachedDevices }) },
      stopBluetoothDevicesDiscovery({ success }) { success({}) },
      createBLEConnection({ success }) { success({}) },
      closeBLEConnection({ success }) { fixture.decoder = new Decoder(); success({}) },
      getBLEDeviceServices({ success }) { success({ services: [{ uuid: SERVICE.toUpperCase() }] }) },
      getBLEDeviceCharacteristics({ success }) {
        success({ characteristics: [
          { uuid: UPLINK.toUpperCase(), properties: { write: true } },
          { uuid: DOWNLINK.toUpperCase(), properties: { notify: true } },
        ] })
      },
      getBLEMTU({ success, fail }) { fixture.mtu ? success({ mtu: fixture.mtu }) : fail({}) },
      notifyBLECharacteristicValueChange({ success }) { success({}) },
      writeBLECharacteristicValue({ deviceId, characteristicId, value, success, fail }) {
        assert.equal(characteristicId.toLowerCase(), UPLINK)
        assert(value.byteLength <= (fixture.mtu ? fixture.mtu - 3 : 20))
        for (const record of fixture.decoder.push(new Uint8Array(value))) {
          const data = fixture.handle(record)
          if (fixture.dropAfter && fixture.offset >= fixture.dropAfter) {
            fixture.dropAfter = 0
            fixture.decoder = new Decoder()
            fixture.connection({ deviceId, connected: false })
            fail({ errCode: 10006 })
            return
          }
          const bytes = jsonRecord(REPLY_MESSAGE, record.requestId, { ok: true, data })
          for (let start = 0; start < bytes.length; start += 20) {
            fixture.notification({
              deviceId, characteristicId: DOWNLINK.toUpperCase(),
              value: bytes.slice(start, start + 20).buffer,
            })
          }
        }
        success({})
      },
    }
  }

  createSocket() {
    let connected
    let message
    let failed
    let index = 0
    const fixture = this
    return {
      onConnect(callback) { connected = callback },
      onMessage(callback) { message = callback },
      onError(callback) { failed = callback },
      onClose() {},
      connect({ address, port }) {
        assert.equal(address, fixture.lan.address)
        assert.equal(port, fixture.lan.port)
        connected()
      },
      write(value) {
        const block = Buffer.from(value)
        const nonce = Buffer.alloc(12)
        nonce.writeUInt32LE(index++, 8)
        const additional = Buffer.alloc(4)
        additional.writeUInt32LE(fixture.offset)
        const decipher = createDecipheriv('aes-256-gcm', Buffer.from(fixture.lan.key, 'hex'), nonce)
        decipher.setAAD(additional)
        decipher.setAuthTag(block.subarray(-16))
        const pixels = Buffer.concat([decipher.update(block.subarray(0, -16)), decipher.final()])
        fixture.photo.set(pixels, fixture.offset)
        fixture.offset += pixels.length
        if (index === fixture.failLanAfter) failed()
        else message({ message: Uint8Array.of(0).buffer })
      },
      close() {},
    }
  }

  handle(record) {
    if (record.kind === PHOTO_MESSAGE) {
      const offset = view(record.body).getUint32(0, true)
      assert.equal(offset, this.offset)
      const part = record.body.subarray(4)
      this.photo.set(part, offset)
      this.offset += part.length
      return { offset: this.offset }
    }
    const request = readJson(record.body)
    this.calls.push(request.action)
    switch (request.action) {
      case 'status': return { version: 1, secure: true, wifi: this.wifi || 'offline', slot: 0 }
      case 'network.join':
        assert.equal(request.ssid, '测试网络')
        this.wifi = 'joining'
        return {}
      case 'photo.start':
        assert.equal(request.size, FRAME_SIZE)
        this.target = request.slot
        return { offset: this.offset, lan: request.transport === 'lan' ? this.lan : undefined }
      case 'photo.commit':
        assert.equal(this.offset, FRAME_SIZE)
        assert.equal(crc32(this.photo), request.checksum)
        this.committed = true
        this.show = request.show
        return { slot: this.target, checksum: request.checksum, showing: request.show ?? true }
      case 'photo.cancel':
        this.offset = 0
        return {}
      default:
        return {}
    }
  }
}

test('discovers the fixture, connects and sends settings and a whole photo', async () => {
  const fixture = new LinkFixture({ mtu: 247 })
  const matches = []
  const link = new DisplayLink(fixture.handlers(), { found: device => matches.push(device.deviceId) })
  await link.scan()
  fixture.found({ devices: [
    { name: 'Unrelated-BLE-device', deviceId: 'old' },
    { localName: 'PaperFrame-0088', deviceId: 'fixture' },
  ] })
  assert.deepEqual(matches, ['fixture'])
  assert.equal((await link.connect('fixture')).secure, true)
  await link.request('network.join', wifiSettings('测试网络', 'testpass'))
  assert.equal((await link.request('status')).wifi, 'joining')
  await link.upload(Buffer.alloc(FRAME_SIZE, 0xaa), 2, () => {}, () => false)
  assert.equal(fixture.committed, true)
  assert.deepEqual(fixture.photo, Buffer.alloc(FRAME_SIZE, 0xaa))
  await link.disconnect()
})

test('a rescan rediscovers an already-known frame from the native device list', async () => {
  const fixture = new LinkFixture({})
  fixture.cachedDevices = [{ name: 'PaperFrame-0088', deviceId: 'fixture' }]
  const found = []
  const link = new DisplayLink(fixture.handlers(), { found: record => found.push(record.deviceId) })
  await link.scan()
  await link.stopScan()
  found.length = 0
  await link.scan()
  assert.deepEqual(fixture.discoverySteps, ['close', 'open', 'discover', 'close', 'open', 'discover'])
  assert.deepEqual(found, ['fixture'])
  await link.stopScan()
})

for (const failLanAfter of [0, 2]) {
  test(failLanAfter ? 'resumes over BLE after a lost Wi-Fi acknowledgement' : 'uploads and commits an authenticated Wi-Fi photo', async () => {
    const lan = { address: '192.168.4.33', port: 43120, key: '1a'.repeat(32), block: 2048 }
    const fixture = new LinkFixture({ lan, failLanAfter })
    const link = new DisplayLink({
      ...fixture.handlers(),
      createTCPSocket: () => fixture.createSocket(),
    }, {})
    const pixels = Buffer.alloc(FRAME_SIZE)
    for (let offset = 0; offset < pixels.length; offset++) pixels[offset] = offset % 251
    const transports = []
    const checkpoints = []
    await link.connect('fixture')
    const show = Boolean(failLanAfter)
    const result = await link.upload(pixels, 2, offset => checkpoints.push(offset), () => false,
      mode => transports.push(mode), show)
    assert.equal(fixture.committed, true)
    assert.equal(result.showing, show)
    assert.equal(fixture.show, show)
    assert.deepEqual(fixture.photo, pixels)
    if (failLanAfter) {
      assert.deepEqual(transports, ['lan', 'fallback'])
      assert.deepEqual(checkpoints.slice(0, 2), [2048, 4096])
      assert.deepEqual(fixture.calls.slice(1), ['photo.start', 'photo.lan.stop', 'photo.start', 'photo.commit'])
    } else {
      assert.deepEqual(transports, ['lan'])
      assert.equal(checkpoints[0], 2048)
      assert.equal(checkpoints.at(-1), FRAME_SIZE)
      assert.deepEqual(fixture.calls.slice(1), ['photo.start', 'photo.commit'])
    }
    await link.disconnect()
  })
}

test('resumes a partial photo after link loss and supports cancellation', async () => {
  const fixture = new LinkFixture({ dropAfter: 256 })
  let disconnects = 0
  const link = new DisplayLink(fixture.handlers(), { disconnected: () => disconnects++ })
  const pixels = Buffer.alloc(FRAME_SIZE, 0x1b)
  await link.connect('fixture')
  await assert.rejects(link.upload(pixels, 1, () => {}, () => false))
  assert.equal(disconnects, 1)
  assert.equal(fixture.offset, 256)
  await link.connect('fixture')
  const checkpoints = []
  await assert.rejects(
    link.upload(pixels, 1, offset => checkpoints.push(offset), () => checkpoints.length > 2),
    /取消/
  )
  assert.equal(checkpoints[0], 256)
  assert.equal(fixture.offset, 0)
  assert.equal(fixture.committed, false)
  assert.equal(fixture.calls.at(-1), 'photo.cancel')
  await link.disconnect()
})
