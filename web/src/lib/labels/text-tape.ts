import { createCanvas, getCanvasContext } from './canvas'
import {
  DESIGN_ACROSS_MARGIN_PT,
  DESIGN_PRINTABLE_WIDTH_PT,
  DESIGN_TAPE_WIDTH_PT,
  LABEL_FONT_FAMILY,
  TEXT_PREVIEW_PX_PER_MM,
} from './constants'

const LINE_HEIGHT_FACTOR = 1.15
const MIN_FONT_SIZE = 4
const FONT_FAMILY = LABEL_FONT_FAMILY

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

export function renderTextTapePreview (text: string, mediaWidthMm: number, pixelRatio = 1): HTMLCanvasElement {
  const fullWidthPx = Math.max(16, Math.round(mediaWidthMm * TEXT_PREVIEW_PX_PER_MM))
  const sideMarginPx = Math.round(fullWidthPx * (DESIGN_ACROSS_MARGIN_PT / DESIGN_TAPE_WIDTH_PT))
  const printableWidthPx = Math.max(1, fullWidthPx - sideMarginPx * 2)
  return renderTextTapeCanvas(text, printableWidthPx, sideMarginPx, pixelRatio)
}

export function renderTextTapePrintCanvas (text: string, printableWidthPx: number): TextTapePrintCanvas {
  const sideMarginPx = Math.max(0, Math.round(printableWidthPx * (DESIGN_ACROSS_MARGIN_PT / DESIGN_PRINTABLE_WIDTH_PT)))
  return {
    canvas: renderTextTapeCanvas(text, printableWidthPx, sideMarginPx),
    sideMarginPx,
  }
}

function getTextTapeMetrics (text: string, printableWidthPx: number, sideMarginPx: number): TextTapeMetrics {
  const lines = text.split('\n').map((line) => line.trim())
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

function renderTextTapeCanvas (
  text: string,
  printableWidthPx: number,
  sideMarginPx: number,
  pixelRatio = 1
): HTMLCanvasElement {
  const metrics = getTextTapeMetrics(text, printableWidthPx, sideMarginPx)
  const canvas = createCanvas(metrics.lengthPx * pixelRatio, metrics.fullWidthPx * pixelRatio)
  const context = getCanvasContext(canvas)

  context.scale(pixelRatio, pixelRatio)
  context.fillStyle = '#ffffff'
  context.fillRect(0, 0, metrics.lengthPx, metrics.fullWidthPx)
  context.fillStyle = '#000000'
  context.font = `700 ${metrics.fontSize}px ${FONT_FAMILY}`
  context.textAlign = 'left'
  context.textBaseline = 'alphabetic'

  const lineMetrics = metrics.lines.map((line) => ({ line, metrics: context.measureText(line) }))
  const maxAscent = Math.max(0, ...lineMetrics.map(({ metrics: measured }) => measured.actualBoundingBoxAscent))
  const maxDescent = Math.max(0, ...lineMetrics.map(({ metrics: measured }) => measured.actualBoundingBoxDescent))
  const totalHeight = (metrics.lines.length - 1) * metrics.lineHeight + maxAscent + maxDescent
  const blockTop = metrics.sideMarginPx + (metrics.printableWidthPx - totalHeight) / 2
  const firstBaseline = blockTop + maxAscent
  const centerX = metrics.lengthPx / 2

  for (const [lineIndex, { line, metrics: measured }] of lineMetrics.entries()) {
    const lineX = centerX - (measured.actualBoundingBoxRight - measured.actualBoundingBoxLeft) / 2
    const baselineY = firstBaseline + metrics.lineHeight * lineIndex
    context.fillText(line, lineX, baselineY)
  }

  return canvas
}
