import type { LabelTemplate } from './templates'

import { getPrintableWidthPx, LABEL_DPI } from './constants'
import { measureTextTapeLengthPx } from './text-tape'

export interface LabelSize {
  lengthMm: number
  widthMm: number
}

export function formatLabelSize ({ lengthMm, widthMm }: LabelSize): string {
  const roundedLength = Math.round(lengthMm * 10) / 10
  const lengthText = Number.isSafeInteger(roundedLength)
    ? String(roundedLength)
    : roundedLength.toFixed(1).replace('.', ',')
  return `${widthMm} × ${lengthText} мм`
}

export function measureLabelSizeMm (template: LabelTemplate, value: string, mediaWidthMm: number): LabelSize {
  const widthMm = template.kind === 'layout' ? template.designMediaWidthMm : mediaWidthMm
  const printableWidthPx = getPrintableWidthPx(widthMm)

  const lengthPx =
    template.kind === 'layout'
      ? Math.ceil(template.lengthPt * (printableWidthPx / (template.paperWidthPt - template.marginAcrossPt * 2)))
      : measureTextTapeLengthPx(value, printableWidthPx)

  return {
    lengthMm: (lengthPx / LABEL_DPI) * 25.4,
    widthMm,
  }
}
