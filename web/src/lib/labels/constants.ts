export const LABEL_DPI = 180
export const PRINT_BODY_LIMIT_BYTES = 64 * 1024
export const PREVIEW_PX_PER_PT = 5
export const TEXT_PREVIEW_PX_PER_MM = 6
export const DESIGN_TAPE_WIDTH_PT = 51.2
export const DESIGN_ACROSS_MARGIN_PT = 3.2
export const DESIGN_PRINTABLE_WIDTH_PT = DESIGN_TAPE_WIDTH_PT - DESIGN_ACROSS_MARGIN_PT * 2
export const FALLBACK_MEDIA_WIDTH_MM = 18
export const MONO_FONT_FAMILY = '"Fira Code", "Noto Sans Symbols 2", monospace'
export const DISPLAY_FONT_FAMILY = '"Barlow", sans-serif'

const PRINTABLE_WIDTH_PX_BY_MEDIA_WIDTH_MM: Record<number, number> = {
  4: 24,
  6: 32,
  9: 50,
  12: 70,
  18: 112,
  24: 128,
}

export function getPrintableWidthPx (mediaWidthMm: number): number {
  const knownWidth = PRINTABLE_WIDTH_PX_BY_MEDIA_WIDTH_MM[mediaWidthMm]
  return knownWidth === undefined ? PRINTABLE_WIDTH_PX_BY_MEDIA_WIDTH_MM[FALLBACK_MEDIA_WIDTH_MM] ?? 112 : knownWidth
}
