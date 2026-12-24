import { createCanvas, getCanvasContext } from './canvas'
import {
  DESIGN_ACROSS_MARGIN_PT,
  DESIGN_PRINTABLE_WIDTH_PT,
  DESIGN_TAPE_WIDTH_PT,
  MONO_FONT_FAMILY,
  TEXT_PREVIEW_PX_PER_MM,
} from './constants'

const LINE_HEIGHT_FACTOR = 1.15
const MIN_FONT_SIZE = 4
const FONT_FAMILY = MONO_FONT_FAMILY

export interface TextTapePrintCanvas {
  canvas: HTMLCanvasElement
  sideMarginPx: number
}

interface TextTapeMetrics {
  alongPadding: number
  fontSize: number
  fullWidthPx: number
  lengthPx: number
  lineHeight: number
  lines: string[]
  printableWidthPx: number
  sideMarginPx: number
}

export function measureTextTapeLengthPx (text: string, printableWidthPx: number): number {
  return getTextTapeMetrics(text, printableWidthPx, 0).lengthPx
}

export function renderTextTapePreview (text: string, mediaWidthMm: number): HTMLCanvasElement {
  const fullWidthPx = Math.max(16, Math.round(mediaWidthMm * TEXT_PREVIEW_PX_PER_MM))
  const sideMarginPx = Math.round(fullWidthPx * (DESIGN_ACROSS_MARGIN_PT / DESIGN_TAPE_WIDTH_PT))
  const printableWidthPx = Math.max(1, fullWidthPx - sideMarginPx * 2)
  return renderTextTapeCanvas(text, printableWidthPx, sideMarginPx)
}

export function renderTextTapePrintCanvas (text: string, printableWidthPx: number): TextTapePrintCanvas {
  const sideMarginPx = Math.max(0, Math.round(printableWidthPx * (DESIGN_ACROSS_MARGIN_PT / DESIGN_PRINTABLE_WIDTH_PT)))
  return {
    canvas: renderTextTapeCanvas(text, printableWidthPx, sideMarginPx),
    sideMarginPx,
  }
}

function getTextTapeMetrics (text: string, printableWidthPx: number, sideMarginPx: number): TextTapeMetrics {
  const lines = text.length > 0 ? text.split('\n') : ['']
  const lineCount = Math.max(1, lines.length)
  const fontSize = Math.max(
    MIN_FONT_SIZE,
    Math.min(printableWidthPx * 0.78, (printableWidthPx * 0.9) / (lineCount * LINE_HEIGHT_FACTOR))
  )
  const lineHeight = fontSize * LINE_HEIGHT_FACTOR
  const font = `700 ${fontSize}px ${FONT_FAMILY}`
  const widestLine = measureWidestLine(lines, font)
  const alongPadding = Math.max(8, Math.round(fontSize * 0.35))
  const lengthPx = Math.max(1, Math.ceil(widestLine + alongPadding * 2))

  return {
    alongPadding,
    fontSize,
    fullWidthPx: printableWidthPx + sideMarginPx * 2,
    lengthPx,
    lineHeight,
    lines,
    printableWidthPx,
    sideMarginPx,
  }
}

function measureWidestLine (lines: string[], font: string): number {
  const canvas = createCanvas(1, 1)
  const context = getCanvasContext(canvas)
  context.font = font
  let widest = 0

  for (const line of lines) {
    widest = Math.max(widest, context.measureText(line).width)
  }

  return widest
}

function renderTextTapeCanvas (text: string, printableWidthPx: number, sideMarginPx: number): HTMLCanvasElement {
  const metrics = getTextTapeMetrics(text, printableWidthPx, sideMarginPx)
  const canvas = createCanvas(metrics.lengthPx, metrics.fullWidthPx)
  const context = getCanvasContext(canvas)

  context.fillStyle = '#ffffff'
  context.fillRect(0, 0, canvas.width, canvas.height)
  context.fillStyle = '#000000'
  context.font = `700 ${metrics.fontSize}px ${FONT_FAMILY}`
  context.textAlign = 'center'
  context.textBaseline = 'middle'

  const totalHeight = metrics.lines.length * metrics.lineHeight
  const startY = metrics.sideMarginPx + (metrics.printableWidthPx - totalHeight) / 2
  const centerX = canvas.width / 2

  for (const [lineIndex, line] of metrics.lines.entries()) {
    const centerY = startY + metrics.lineHeight * (lineIndex + 0.5)
    context.fillText(line, centerX, centerY)
  }

  return canvas
}
