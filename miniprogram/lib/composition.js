const { WIDTH, HEIGHT } = require('./epaper')
const WHITE = '#fff'
const INK = '#000'
const RED = '#cc1814'
const YELLOW = '#ffdb00'

function photoDecoration(ctx, edit) {
  const { layout, caption, stamp, stampDate, textSize } = edit
  let footer = HEIGHT - 44
  let color = WHITE
  ctx.textAlign = 'center'
  ctx.textBaseline = 'middle'
  if (layout !== 'full') {
    const film = layout === 'film'
    const border = layout === 'border' ? 12 : 28
    const bottom = layout === 'instant' ? 106 : film ? 64 : border
    const top = film ? 40 : border
    ctx.fillStyle = film ? INK : WHITE
    ctx.fillRect(0, 0, WIDTH, top)
    ctx.fillRect(0, HEIGHT - bottom, WIDTH, bottom)
    ctx.fillRect(0, top, border, HEIGHT - top - bottom)
    ctx.fillRect(WIDTH - border, top, border, HEIGHT - top - bottom)
    if (layout === 'instant') {
      footer = HEIGHT - 66
      color = INK
    } else if (layout === 'diptych') {
      ctx.fillRect(Math.floor(WIDTH / 2) - 8, top, 16, HEIGHT - top - bottom)
    } else if (layout === 'ticket' || film) {
      ctx.fillStyle = film ? WHITE : INK
      const step = film ? 51 : 52
      for (let x = 72; x < WIDTH - 52; x += step) {
        ctx.fillRect(x, 13, 18, 11)
        ctx.fillRect(x, HEIGHT - 24, 18, 11)
      }
      if (film) footer = HEIGHT - 42
    }
  }
  const date = stamp ? new Date(stampDate) : null
  const pad = value => String(value).padStart(2, '0')
  const dateLabel = date ? [date.getFullYear(), pad(date.getMonth() + 1), pad(date.getDate())].join('.') : ''
  const timeLabel = stamp === 'time' ? ' ' + pad(date.getHours()) + ':' + pad(date.getMinutes()) : ''
  if (caption || dateLabel) {
    const top = footer - (caption && dateLabel ? 17 : 0)
    if (color === WHITE && layout !== 'film') {
      ctx.fillStyle = INK
      ctx.fillRect(56, top - Math.max(textSize, 24) / 2 - 9, WIDTH - 112,
        Math.max(textSize, 24) + (caption && dateLabel ? 36 : 16))
    }
    ctx.fillStyle = color
    if (caption) {
      ctx.font = '600 ' + textSize + 'px sans-serif'
      ctx.fillText(caption.trim(), WIDTH / 2, top, WIDTH - 130)
    }
    if (dateLabel) {
      ctx.font = '22px monospace'
      ctx.fillText(dateLabel + timeLabel, WIDTH / 2, caption ? top + textSize / 2 + 16 : top, WIDTH - 130)
    }
  }
}

function wrapLine(ctx, value, width) {
  const lines = []
  let current = ''
  for (const char of value) {
    if (current && ctx.measureText(current + char).width > width) {
      lines.push(current)
      current = char
    } else current += char
  }
  lines.push(current)
  return lines
}

function drawNote(ctx, { title, content, theme }) {
  ctx.fillStyle = WHITE
  ctx.fillRect(0, 0, WIDTH, HEIGHT)
  ctx.fillStyle = theme === 'yellow' ? YELLOW : theme === 'ink' ? INK : RED
  ctx.fillRect(0, 0, WIDTH, 130)
  ctx.fillStyle = theme === 'yellow' ? INK : WHITE
  ctx.font = '700 43px sans-serif'
  ctx.textBaseline = 'middle'
  ctx.fillText(title || '便签', 56, 69, WIDTH - 112)

  ctx.fillStyle = INK
  ctx.font = '30px sans-serif'
  let y = 173
  let remaining = 8
  for (const paragraph of content.split('\n')) {
    const check = /^\[( |x|!)\]\s*/i.exec(paragraph)
    const text = check ? paragraph.slice(check[0].length) : paragraph
    const left = check ? 96 : 58
    const lines = wrapLine(ctx, text, WIDTH - left - 56)
    if (check && remaining) {
      ctx.strokeStyle = check[1] === '!' ? RED : INK
      ctx.lineWidth = 3
      ctx.strokeRect(58, y - 12, 22, 22)
      if (check[1].toLowerCase() !== ' ') {
        ctx.fillStyle = check[1] === '!' ? RED : INK
        ctx.fillRect(64, y - 6, 11, 11)
        ctx.fillStyle = INK
      }
    }
    for (const line of lines) {
      if (remaining === 0) throw new Error('便签内容超出一屏，请缩短文字或减少换行')
      ctx.fillText(line, left, y)
      y += 44
      remaining--
    }
  }
}

module.exports = { photoDecoration, drawNote }
