const MAX_BODY = 1024
const HEADER = 5
const CONTROL_MESSAGE = 1
const PHOTO_MESSAGE = 2
const REPLY_MESSAGE = 3

function view(bytes) {
  return new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength)
}

function crc32(bytes) {
  let crc = 0xffffffff
  for (const byte of bytes) {
    crc ^= byte
    for (let bit = 0; bit < 8; bit++) {
      crc = (crc >>> 1) ^ (crc & 1 ? 0xedb88320 : 0)
    }
  }
  return (crc ^ 0xffffffff) >>> 0
}

function utf8(text) {
  const encoded = encodeURIComponent(text)
  const bytes = []
  for (let i = 0; i < encoded.length; i++) {
    if (encoded[i] === '%') {
      bytes.push(parseInt(encoded.slice(i + 1, i + 3), 16))
      i += 2
    } else {
      bytes.push(encoded.charCodeAt(i))
    }
  }
  return Uint8Array.from(bytes)
}

function fromUtf8(bytes) {
  return decodeURIComponent(Array.from(bytes, byte => '%' + (byte + 256).toString(16).slice(1)).join(''))
}

function encodeRecord(kind, requestId, body) {
  if (body.length > MAX_BODY) throw new Error('蓝牙消息超出长度限制')
  const bytes = new Uint8Array(HEADER + body.length)
  const data = view(bytes)
  data.setUint16(0, body.length, true)
  data.setUint8(2, kind)
  data.setUint16(3, requestId, true)
  bytes.set(body, HEADER)
  return bytes
}

function jsonRecord(kind, requestId, data) {
  return encodeRecord(kind, requestId, utf8(JSON.stringify(data)))
}

function readJson(body) {
  const parsed = JSON.parse(fromUtf8(body))
  if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) {
    throw new Error('设备消息格式不正确')
  }
  return parsed
}

class Decoder {
  constructor() {
    this.partial = new Uint8Array()
  }

  push(chunk) {
    const data = new Uint8Array(this.partial.length + chunk.length)
    data.set(this.partial)
    data.set(chunk, this.partial.length)
    const reader = view(data)
    const records = []
    let cursor = 0
    while (cursor + HEADER <= data.length) {
      const size = reader.getUint16(cursor, true)
      const kind = data[cursor + 2]
      if (size > MAX_BODY || kind < CONTROL_MESSAGE || kind > REPLY_MESSAGE) {
        throw new Error('设备蓝牙协议不匹配，请重新连接')
      }
      const end = cursor + HEADER + size
      if (end > data.length) break
      records.push({
        kind,
        requestId: reader.getUint16(cursor + 3, true),
        body: data.subarray(cursor + HEADER, end),
      })
      cursor = end
    }
    this.partial = data.slice(cursor)
    return records
  }
}

function wifiSettings(ssid, password) {
  if (!ssid || utf8(ssid).length > 32) throw new Error('Wi-Fi 名称需占 1–32 字节')
  if (password && (utf8(password).length < 8 || utf8(password).length > 63)) {
    throw new Error('Wi-Fi 密码需占 8–63 字节')
  }
  if (/[\u0000-\u001f\u007f]/.test(ssid + password)) {
    throw new Error('网络名称和密码里不能有换行或其他控制字符')
  }
  return { ssid, password }
}

function weatherLocation(latText, lonText) {
  const latitude = Number(latText)
  const longitude = Number(lonText)
  if (!latText.trim() || !lonText.trim() ||
      !Number.isFinite(latitude) || Math.abs(latitude) > 90 ||
      !Number.isFinite(longitude) || Math.abs(longitude) > 180) {
    throw new Error('请输入有效的纬度和经度')
  }
  return { latitude, longitude }
}

module.exports = {
  CONTROL_MESSAGE, PHOTO_MESSAGE, REPLY_MESSAGE, HEADER, view, crc32,
  encodeRecord, jsonRecord, readJson, Decoder, wifiSettings, weatherLocation,
}
