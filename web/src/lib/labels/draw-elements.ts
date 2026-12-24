import qrcode from 'qrcode-generator'

import type { ImageElement, LayoutElement, QrElement, TextElement } from './templates'

import { getLoadedImage } from './assets'
import { LABEL_FONT_FAMILY } from './constants'

const LINE_HEIGHT_FACTOR = 1.15

interface FittedText {
  fontSize: number
  lineHeight: number
  lines: string[]
}

export function drawLayoutElements (
  context: CanvasRenderingContext2D,
  elements: LayoutElement[],
  value: string,
  pxPerPt: number
): void {
  for (const element of elements) {
    if (element.kind === 'text') {
      drawTextElement(context, element, value, pxPerPt)
    } else if (element.kind === 'qr') {
      drawQrElement(context, element, value, pxPerPt)
    } else {
      const image = getLoadedImage(element.src)
      if (image) {
        drawImageElement(context, element, image, pxPerPt)
      }
    }
  }
}

function drawImageElement (
  context: CanvasRenderingContext2D,
  element: ImageElement,
  image: HTMLImageElement,
  pxPerPt: number
): void {
  const x = element.x * pxPerPt
  const y = element.y * pxPerPt
  const width = element.width * pxPerPt
  const height = element.height * pxPerPt

  context.fillStyle = '#ffffff'
  context.fillRect(x, y, width, height)

  const imageAspect = image.naturalWidth / image.naturalHeight
  const boxAspect = width / height
  let drawWidth = width
  let drawHeight = height
  let drawX = x
  let drawY = y

  if (imageAspect > boxAspect) {
    drawHeight = width / imageAspect
    drawY = y + (height - drawHeight) / 2
  } else {
    drawWidth = height * imageAspect
    drawX = x + (width - drawWidth) / 2
  }

  context.drawImage(image, drawX, drawY, drawWidth, drawHeight)
}

function drawQrElement (
  context: CanvasRenderingContext2D,
  element: QrElement,
  value: string,
  pxPerPt: number
): void {
  const data = resolveValue(element.data, value)
  const x = element.x * pxPerPt
  const y = element.y * pxPerPt
  const width = element.width * pxPerPt
  const height = element.height * pxPerPt

  context.fillStyle = '#ffffff'
  context.fillRect(x, y, width, height)

  if (data.length === 0) {
    return
  }

  const qr = qrcode(0, element.errorCorrection)
  qr.addData(data)
  qr.make()

  const moduleCount = qr.getModuleCount()
  const totalCells = moduleCount + element.paddingModules * 2
  const cellSize = Math.min(width, height) / totalCells
  const totalSize = cellSize * totalCells
  const originX = x + (width - totalSize) / 2
  const originY = y + (height - totalSize) / 2

  drawQrModules(context, qr, element, originX, originY, cellSize)
}

function drawQrModules (
  context: CanvasRenderingContext2D,
  qr: ReturnType<typeof qrcode>,
  element: QrElement,
  originX: number,
  originY: number,
  cellSize: number
): void {
  const moduleCount = qr.getModuleCount()
  const modulesX = originX + element.paddingModules * cellSize
  const modulesY = originY + element.paddingModules * cellSize

  context.fillStyle = '#000000'
  for (let row = 0; row < moduleCount; row++) {
    for (let column = 0; column < moduleCount; column++) {
      if (!qr.isDark(row, column)) {
        continue
      }
      const left = Math.round(modulesX + column * cellSize)
      const top = Math.round(modulesY + row * cellSize)
      const right = Math.round(modulesX + (column + 1) * cellSize)
      const bottom = Math.round(modulesY + (row + 1) * cellSize)
      context.fillRect(left, top, Math.max(1, right - left), Math.max(1, bottom - top))
    }
  }
}

function drawTextElement (
  context: CanvasRenderingContext2D,
  element: TextElement,
  value: string,
  pxPerPt: number
): void {
  const text = resolveValue(element.text, value)
  if (text.length === 0) {
    return
  }

  const x = element.x * pxPerPt
  const y = element.y * pxPerPt
  const width = element.width * pxPerPt
  const height = element.height * pxPerPt
  const fitted = fitText(context, text, element, width, height, pxPerPt)

  context.save()
  context.fillStyle = '#000000'
  context.font = `${element.fontWeight} ${fitted.fontSize}px ${LABEL_FONT_FAMILY}`
  context.textBaseline = 'alphabetic'

  const lineMetrics = fitted.lines.map((line) => ({ line, metrics: context.measureText(line) }))
  const maxAscent = Math.max(0, ...lineMetrics.map(({ metrics }) => metrics.actualBoundingBoxAscent))
  const maxDescent = Math.max(0, ...lineMetrics.map(({ metrics }) => metrics.actualBoundingBoxDescent))
  const totalHeight = (fitted.lines.length - 1) * fitted.lineHeight + maxAscent + maxDescent

  let blockTop = y
  if (element.verticalAlign === 'center') {
    blockTop = y + (height - totalHeight) / 2
  } else if (element.verticalAlign === 'bottom') {
    blockTop = y + height - totalHeight
  }
  const firstBaseline = blockTop + maxAscent

  for (const [lineIndex, { line, metrics }] of lineMetrics.entries()) {
    const lineX = getLineX(element, x, width, metrics)
    const baselineY = firstBaseline + fitted.lineHeight * lineIndex
    context.fillText(line, lineX, baselineY)
  }

  context.restore()
}

function fitText (
  context: CanvasRenderingContext2D,
  text: string,
  element: TextElement,
  width: number,
  height: number,
  pxPerPt: number
): FittedText {
  const lines = text.split('\n').map((line) => line.trim())
  const baseSize = element.fontSizePt * pxPerPt
  const minSize = Math.max(4, baseSize * 0.3)
  let fontSize = baseSize
  let lineHeight = fontSize * LINE_HEIGHT_FACTOR

  for (let attempt = 0; attempt < 60; attempt++) {
    context.font = `${element.fontWeight} ${fontSize}px ${LABEL_FONT_FAMILY}`
    let widestLine = 0

    for (const line of lines) {
      widestLine = Math.max(widestLine, context.measureText(line).width)
    }

    const totalHeight = lines.length * lineHeight
    if (widestLine <= width && totalHeight <= height) {
      break
    }
    if (fontSize <= minSize) {
      break
    }
    fontSize = Math.max(minSize, fontSize * 0.94)
    lineHeight = fontSize * LINE_HEIGHT_FACTOR
  }

  return { fontSize, lineHeight, lines }
}

function getLineX (
  element: TextElement,
  x: number,
  width: number,
  metrics: TextMetrics
): number {
  if (element.horizontalAlign === 'center') {
    return x + width / 2 - (metrics.actualBoundingBoxRight - metrics.actualBoundingBoxLeft) / 2
  }
  return element.horizontalAlign === 'right' ? x + width - metrics.width : x
}

function resolveValue (source: ((value: string) => string) | string, value: string): string {
  return typeof source === 'function' ? source(value) : source
}
