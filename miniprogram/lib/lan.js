const { gcm } = require('./vendor/aes-gcm')
const { view } = require('./protocol')

const TAG_BYTES = 16
const WAIT_MS = 5000

function sealPhotoBlock(key, index, offset, plaintext) {
  const nonce = new Uint8Array(12)
  const additional = new Uint8Array(4)
  view(nonce).setUint32(8, index, true)
  view(additional).setUint32(0, offset, true)
  return gcm(key, nonce, additional).encrypt(plaintext)
}

async function uploadLan(api, offer, pixels, start, onProgress, isCancelled) {
  if (!offer || typeof offer.address !== 'string' ||
      !/^\d{1,3}(\.\d{1,3}){3}$/.test(offer.address) ||
      !Number.isInteger(offer.port) || offer.port < 1 || offer.port > 65535 ||
      offer.block !== 2048 || !/^[0-9a-f]{64}$/.test(offer.key)) {
    throw new Error('相框返回的局域网参数无效')
  }

  const key = Uint8Array.from(offer.key.match(/../g), pair => parseInt(pair, 16))
  const socket = api.createTCPSocket()
  let waiting
  let linkError

  function settle(kind, error) {
    if (!waiting || (kind && waiting.kind !== kind)) return
    const task = waiting
    waiting = null
    clearInterval(task.timer)
    if (error) task.reject(error)
    else task.resolve()
  }

  function socketFailed(message) {
    linkError = new Error(message)
    settle(null, linkError)
  }

  socket.onConnect(() => settle('connect'))
  socket.onMessage(({ message }) => {
    const bytes = new Uint8Array(message)
    const error = bytes.length === 1 && bytes[0] === 0 ? null : new Error('相框未接收 Wi-Fi 分片')
    settle('data', error)
  })
  socket.onError(() => socketFailed('无法连接相框的局域网地址'))
  socket.onClose(() => socketFailed('Wi-Fi 传图连接已关闭'))

  function wait(kind, send) {
    if (linkError) return Promise.reject(linkError)
    if (isCancelled()) return Promise.reject(new Error('已取消传图'))
    return new Promise((resolve, reject) => {
      waiting = { kind, resolve, reject }
      const deadline = Date.now() + WAIT_MS
      waiting.timer = setInterval(() => {
        if (isCancelled()) settle(kind, new Error('已取消传图'))
        else if (Date.now() >= deadline) settle(kind, new Error('Wi-Fi 传图超时'))
      }, 100)
      try {
        send()
      } catch (error) {
        settle(kind, error)
      }
    })
  }

  try {
    await wait('connect', () => socket.connect({ address: offer.address, port: offer.port, timeout: 3 }))
    let offset = start
    for (let index = 0; offset < pixels.length; index++) {
      const next = Math.min(offset + offer.block, pixels.length)
      const encrypted = sealPhotoBlock(key, index, offset, pixels.subarray(offset, next))
      if (encrypted.length !== next - offset + TAG_BYTES) throw new Error('图片加密失败')
      await wait('data', () => socket.write(encrypted.buffer))
      offset = next
      onProgress(offset)
    }
    return offset
  } finally {
    key.fill(0)
    socket.close()
  }
}

module.exports = { uploadLan, sealPhotoBlock }
