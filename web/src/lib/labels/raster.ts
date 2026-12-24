import type { LabelTemplate, LayoutOrientation, LayoutTemplate } from './templates'

import { preloadLayoutImages, waitForFonts } from './assets'
import { getCanvasContext } from './canvas'
import { PRINT_BODY_LIMIT_BYTES } from './constants'
import { renderLayoutCanvas } from './layout'
import { renderTextTapePrintCanvas } from './text-tape'

const INK_THRESHOLD = 150

export interface PrinterBitmap {
  bytes: Uint8Array
  lengthPx: number
  paddedLengthPx: number
  widthPx: number
}

interface RasterOptions {
  acrossOffsetPx: number
  lengthPx: number
  orientation: LayoutOrientation
  printableWidthPx: number
}

interface SourcePoint {
  x: number
  y: number
}

export async function renderTemplateBitmap (
  template: LabelTemplate,
  value: string,
  printableWidthPx: number
): Promise<PrinterBitmap> {
  await waitForFonts()

  if (template.kind === 'text-tape') {
    return renderTextTapeBitmap(value, printableWidthPx)
  }

  await preloadLayoutImages(template)
  return renderLayoutBitmap(template, value, printableWidthPx)
}

function canvasToPrinterBitmap (canvas: HTMLCanvasElement, options: RasterOptions): PrinterBitmap {
  const { acrossOffsetPx, lengthPx, orientation, printableWidthPx } = options
  if (printableWidthPx <= 0 || lengthPx <= 0) {
    throw new Error('Принтер вернул некорректную ширину печатной области')
  }

  const paddedLengthPx = getPaddedLength(lengthPx, printableWidthPx)
  const byteLength = (paddedLengthPx * printableWidthPx) / 8
  if (byteLength > PRINT_BODY_LIMIT_BYTES) {
    throw new Error(
      'Наклейка получилась слишком длинной: больше 64 КБ данных. Сократите текст или выберите другой макет.'
    )
  }

  const isInk = createInkReader(canvas)
  const bytes = new Uint8Array(byteLength)
  const rasterOptions = { acrossOffsetPx, lengthPx, orientation, printableWidthPx }

  for (let row = 0; row < lengthPx; row++) {
    for (let column = 0; column < printableWidthPx; column++) {
      const point = getSourcePoint(row, column, rasterOptions)
      if (isInk(point.x, point.y)) {
        setInkBit(bytes, row * printableWidthPx + column)
      }
    }
  }

  return { bytes, lengthPx, paddedLengthPx, widthPx: printableWidthPx }
}

function createInkReader (canvas: HTMLCanvasElement): (x: number, y: number) => boolean {
  const context = getCanvasContext(canvas)
  const { data } = context.getImageData(0, 0, canvas.width, canvas.height)

  return (x: number, y: number): boolean => {
    if (x < 0 || x >= canvas.width || y < 0 || y >= canvas.height) {
      return false
    }
    const index = (y * canvas.width + x) * 4
    const red = data[index] ?? 255
    const green = data[index + 1] ?? 255
    const blue = data[index + 2] ?? 255
    const alpha = data[index + 3] ?? 255
    return alpha >= 128 && red * 0.299 + green * 0.587 + blue * 0.114 < INK_THRESHOLD
  }
}

function getPaddedLength (lengthPx: number, printableWidthPx: number): number {
  let paddedLengthPx = lengthPx
  while ((paddedLengthPx * printableWidthPx) % 8 !== 0) {
    paddedLengthPx += 1
  }
  return paddedLengthPx
}

function getSourcePoint (row: number, column: number, options: RasterOptions): SourcePoint {
  return options.orientation === 'landscape' ? { x: row, y: options.acrossOffsetPx + column } : { x: options.acrossOffsetPx + column, y: row }
}

function renderLayoutBitmap (
  template: LayoutTemplate,
  value: string,
  printableWidthPx: number
): PrinterBitmap {
  const designPrintableWidthPt = template.paperWidthPt - template.marginAcrossPt * 2
  const scale = printableWidthPx / designPrintableWidthPt
  const canvas = renderLayoutCanvas(template, value, scale)
  const acrossOffsetPx = Math.round(template.marginAcrossPt * scale)
  const lengthPx = template.orientation === 'landscape' ? canvas.width : canvas.height

  return canvasToPrinterBitmap(canvas, {
    acrossOffsetPx,
    lengthPx,
    orientation: template.orientation,
    printableWidthPx,
  })
}

function renderTextTapeBitmap (text: string, printableWidthPx: number): PrinterBitmap {
  const { canvas, sideMarginPx } = renderTextTapePrintCanvas(text, printableWidthPx)
  return canvasToPrinterBitmap(canvas, {
    acrossOffsetPx: sideMarginPx,
    lengthPx: canvas.width,
    orientation: 'landscape',
    printableWidthPx,
  })
}

function setInkBit (bytes: Uint8Array, bitIndex: number): void {
  const byteIndex = bitIndex >> 3
  bytes[byteIndex] = (bytes[byteIndex] ?? 0) | (0x80 >> (bitIndex & 7))
}
