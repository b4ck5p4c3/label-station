import type { LayoutTemplate } from './templates'

import { createCanvas, getCanvasContext } from './canvas'
import { PREVIEW_PX_PER_PT } from './constants'
import { drawLayoutElements } from './draw-elements'

interface AuthoredDimensions {
  heightPt: number
  widthPt: number
}

export function getAuthoredDimensions (template: LayoutTemplate): AuthoredDimensions {
  return template.orientation === 'landscape' ? { heightPt: template.paperWidthPt, widthPt: template.lengthPt } : { heightPt: template.lengthPt, widthPt: template.paperWidthPt }
}

export function renderLayoutCanvas (
  template: LayoutTemplate,
  value: string,
  pxPerPt: number
): HTMLCanvasElement {
  const { heightPt, widthPt } = getAuthoredDimensions(template)
  const canvas = createCanvas(widthPt * pxPerPt, heightPt * pxPerPt)
  const context = getCanvasContext(canvas)

  context.fillStyle = '#ffffff'
  context.fillRect(0, 0, canvas.width, canvas.height)
  drawLayoutElements(context, template.elements, value, pxPerPt)

  return canvas
}

export function renderLayoutPreview (template: LayoutTemplate, value: string, pixelRatio = 1): HTMLCanvasElement {
  return renderLayoutCanvas(template, value, PREVIEW_PX_PER_PT * pixelRatio)
}
