const WIDTH = 768
const HEIGHT = 552
const FRAME_SIZE = WIDTH * HEIGHT / 4
// Approximate the rounded active area of the SE0398NZ07-FNG-A0 prototype.
const CORNER_RADIUS = 54
// Byte order within a pixel group and color indices match the panel RAM.
const PALETTE = [[0, 0, 0], [255, 255, 255], [255, 219, 0], [204, 24, 20]]
const THRESHOLDS = [
  [-15, 1, -11, 5], [9, -7, 13, -3], [-9, 7, -13, 3], [15, -1, 11, -5],
]
const DIFFUSION = {
  floyd: [16, [[1, 0, 7], [-1, 1, 3], [0, 1, 5], [1, 1, 1]]],
  stucki: [42, [[1, 0, 8], [2, 0, 4], [-2, 1, 2], [-1, 1, 4], [0, 1, 8], [1, 1, 4], [2, 1, 2],
    [-2, 2, 1], [-1, 2, 2], [0, 2, 4], [1, 2, 2], [2, 2, 1]]],
  jarvis: [48, [[1, 0, 7], [2, 0, 5], [-2, 1, 3], [-1, 1, 5], [0, 1, 7], [1, 1, 5], [2, 1, 3],
    [-2, 2, 1], [-1, 2, 3], [0, 2, 5], [1, 2, 3], [2, 2, 1]]],
  burkes: [32, [[1, 0, 8], [2, 0, 4], [-2, 1, 2], [-1, 1, 4], [0, 1, 8], [1, 1, 4], [2, 1, 2]]],
  sierra: [4, [[1, 0, 2], [-1, 1, 1], [0, 1, 1]]],
  atkinson: [8, [[1, 0, 1], [2, 0, 1], [-1, 1, 1], [0, 1, 1], [1, 1, 1], [0, 2, 1]]],
}
const MATRIX = [[0, 2], [3, 1]]

function cover(sourceWidth, sourceHeight) {
  if (!(sourceWidth > 0 && sourceHeight > 0)) throw new Error('图片尺寸无效')
  const scale = Math.max(WIDTH / sourceWidth, HEIGHT / sourceHeight)
  const width = WIDTH / scale
  const height = HEIGHT / scale
  return [(sourceWidth - width) / 2, (sourceHeight - height) / 2, width, height]
}

function cropTransform(width, height, { angle, zoom, panX, panY }) {
  const radians = angle * Math.PI / 180
  const cos = Math.abs(Math.cos(radians)) < 1e-10 ? 0 : Math.cos(radians)
  const sin = Math.abs(Math.sin(radians)) < 1e-10 ? 0 : Math.sin(radians)
  const c = Math.abs(cos)
  const s = Math.abs(sin)
  const requiredX = c * WIDTH + s * HEIGHT
  const requiredY = s * WIDTH + c * HEIGHT
  const scale = Math.max(requiredX / width, requiredY / height) * zoom / 100
  const freeX = Math.max(0, (width * scale - requiredX) / 2)
  const freeY = Math.max(0, (height * scale - requiredY) / 2)
  const extentX = c * freeX + s * freeY
  const extentY = s * freeX + c * freeY
  const dx = panX * extentX
  const dy = panY * extentY
  const u = Math.max(-freeX, Math.min(freeX, dx * cos + dy * sin))
  const v = Math.max(-freeY, Math.min(freeY, -dx * sin + dy * cos))
  return {
    width: width * scale, height: height * scale,
    x: WIDTH / 2 + u * cos - v * sin, y: HEIGHT / 2 + u * sin + v * cos, extentX, extentY,
  }
}

function cornerInset(y) {
  const distance = CORNER_RADIUS - Math.min(y + .5, HEIGHT - y - .5)
  if (distance <= 0) return 0
  return Math.round(CORNER_RADIUS - Math.sqrt(CORNER_RADIUS ** 2 - distance ** 2))
}

function autoLevels(rgba) {
  const histogram = new Uint32Array(256)
  let count = 0
  for (let i = 0; i < rgba.length; i += 4) {
    if (!rgba[i + 3]) continue
    histogram[Math.round(.30 * rgba[i] + .59 * rgba[i + 1] + .11 * rgba[i + 2])]++
    count++
  }
  let low = 0, high = 255
  for (let sum = 0; low < 255 && (sum += histogram[low]) < count * .02; low++) {}
  for (let sum = 0; high > 0 && (sum += histogram[high]) < count * .02; high--) {}
  return high - low >= 24 ? { black: low, scale: 255 / (high - low) } : { black: 0, scale: 1 }
}

const LINEAR = Float32Array.from({ length: 256 }, (_, i) => {
  const value = i / 255
  return (value <= .04045 ? value / 12.92 : ((value + .055) / 1.055) ** 2.4) * 255
})

function quantize(rgba, {
  brightness = 0, contrast = 0, saturation = 0, warmth = 0, dither = 'ordered', levels = false, space = 'standard',
} = {}) {
  if (rgba.length !== WIDTH * HEIGHT * 4) throw new Error('图片像素数据不完整')
  // The wire format is rectangular. Send white in the clipped corners.
  const packed = new Uint8Array(FRAME_SIZE).fill(0x55)
  const preview = new Uint8ClampedArray(rgba.length)
  const contrastScale = 1 + contrast / 100
  const saturationScale = 1 + saturation / 100
  const colorCount = saturation === -100 ? 2 : PALETTE.length
  const bias = 128 * (1 - contrastScale) + brightness * 2.55
  const clamp = value => Math.min(255, Math.max(0, value))
  const { black, scale } = levels ? autoLevels(rgba) : { black: 0, scale: 1 }
  const kernel = DIFFUSION[dither]
  const errors = kernel ? Array.from({ length: 3 }, () => new Float32Array(WIDTH * 3)) : null
  const metric = space === 'linear' ? value => LINEAR[Math.round(clamp(value))] : value => value
  const weights = space === 'srgb' ? [1, 1, 1] : [.30, .59, .11]
  const targets = PALETTE.map(color => color.map(metric))
  for (let y = 0; y < HEIGHT; y++) {
    const inset = cornerInset(y)
    const rowErrors = errors?.[y % 3]
    for (let x = inset; x < WIDTH - inset; x++) {
      const pixel = y * WIDTH + x
      const index = pixel * 4
      const alpha = rgba[index + 3] / 255
      const paper = 255 * (1 - alpha)
      let delta = 0
      if (dither === 'ordered') delta = THRESHOLDS[y & 3][x & 3] * 2
      if (dither === 'bayer8') delta = (THRESHOLDS[y & 3][x & 3] + MATRIX[(y >> 2) & 1][(x >> 2) & 1] / 2 - .75) * 2
      const red = (rgba[index] - black) * scale
      const green = (rgba[index + 1] - black) * scale
      const blue = (rgba[index + 2] - black) * scale
      const gray = .30 * red + .59 * green + .11 * blue
      const r = clamp((gray + (red - gray) * saturationScale) * contrastScale + bias + warmth) * alpha + paper + delta + (rowErrors?.[x * 3] || 0)
      const g = clamp((gray + (green - gray) * saturationScale) * contrastScale + bias) * alpha + paper + delta + (rowErrors?.[x * 3 + 1] || 0)
      const b = clamp((gray + (blue - gray) * saturationScale) * contrastScale + bias - warmth) * alpha + paper + delta + (rowErrors?.[x * 3 + 2] || 0)
      const mr = metric(r), mg = metric(g), mb = metric(b)
      let best = 0
      let distance = Infinity
      for (let color = 0; color < colorCount; color++) {
        const [pr, pg, pb] = targets[color]
        const next = weights[0] * (mr - pr) ** 2 + weights[1] * (mg - pg) ** 2 + weights[2] * (mb - pb) ** 2
        if (next < distance) {
          distance = next
          best = color
        }
      }
      if (kernel) {
        const [divisor, neighbors] = kernel
        const [pr, pg, pb] = PALETTE[best]
        for (const [dx, dy, weight] of neighbors) {
          const column = x + dx
          if (column < 0 || column >= WIDTH) continue
          const next = errors[(y + dy) % 3]
          const fraction = weight / divisor
          next[column * 3] += (r - pr) * fraction
          next[column * 3 + 1] += (g - pg) * fraction
          next[column * 3 + 2] += (b - pb) * fraction
        }
      }
      const shift = 6 - 2 * (pixel & 3)
      packed[pixel >> 2] = (packed[pixel >> 2] & ~(3 << shift)) | (best << shift)
      preview.set(PALETTE[best], index)
      preview[index + 3] = 255
    }
    if (rowErrors) rowErrors.fill(0)
  }
  return { packed, preview }
}

module.exports = { WIDTH, HEIGHT, FRAME_SIZE, CORNER_RADIUS, PALETTE, cover, cropTransform, quantize }
