export interface ImageElement extends LayoutElementBase {
  kind: 'image'
  src: string
}
export type LabelTemplate = LayoutTemplate | TextTapeTemplate
export type LayoutElement = ImageElement | QrElement | TextElement

export interface LayoutField {
  defaultValue: string
  helper: string
  inputMode: 'numeric' | 'text'
  label: string
  maxLength: number
  placeholder: string
  sanitize: ((value: string) => string) | null
}

export type LayoutOrientation = 'landscape' | 'portrait'

export interface LayoutTemplate extends BaseTemplate {
  designMediaWidthMm: number
  elements: LayoutElement[]
  kind: 'layout'
  lengthPt: number
  marginAcrossPt: number
  orientation: LayoutOrientation
  paperWidthPt: number
  sourceLayout: string
}

export interface QrElement extends LayoutElementBase {
  data: ((value: string) => string) | string
  errorCorrection: 'H' | 'L' | 'M' | 'Q'
  kind: 'qr'
  paddingModules: number
}

export type TextAlign = 'center' | 'left' | 'right'

export interface TextElement extends LayoutElementBase {
  fontFamily: 'Barlow' | 'Fira Code'
  fontSizePt: number
  fontWeight: 700
  horizontalAlign: TextAlign
  kind: 'text'
  text: ((value: string) => string) | string
  verticalAlign: VerticalAlign
}

export interface TextTapeTemplate extends BaseTemplate {
  kind: 'text-tape'
}

export type VerticalAlign = 'bottom' | 'center' | 'top'

interface BaseTemplate {
  field: LayoutField
  id: string
  title: string
}

interface LayoutElementBase {
  height: number
  width: number
  x: number
  y: number
}

const digitsOnly = (value: string) => value.replaceAll(/\D/g, '')

export const LABEL_TEMPLATES: LabelTemplate[] = [
  {
    field: {
      defaultValue: 'B4CKSP4CE',
      helper: '',
      inputMode: 'text',
      label: 'Label text',
      maxLength: 200,
      placeholder: 'Enter text…',
      sanitize: null,
    },
    id: 'text',
    kind: 'text-tape',
    title: 'Text',
  },
  {
    designMediaWidthMm: 18,
    elements: [
      {
        data: (value) => value,
        errorCorrection: 'M',
        height: 44.8,
        kind: 'qr',
        paddingModules: 2,
        width: 44.8,
        x: 6.4,
        y: 3.2,
      },
    ],
    field: {
      defaultValue: 'https://b4ck5p4ce.ru',
      helper: 'A link or text to be encoded in the QR code.',
      inputMode: 'text',
      label: 'QR code contents',
      maxLength: 200,
      placeholder: 'https://example.com',
      sanitize: null,
    },
    id: 'qr',
    kind: 'layout',
    lengthPt: 57.6,
    marginAcrossPt: 3.2,
    orientation: 'landscape',
    paperWidthPt: 51.2,
    sourceLayout: 'qr-code',
    title: 'QR code',
  },
  {
    designMediaWidthMm: 18,
    elements: [
      {
        data: (value) => `https://i.bksp.in/${value}`,
        errorCorrection: 'M',
        height: 46.4,
        kind: 'qr',
        paddingModules: 2,
        width: 46.4,
        x: 2.4,
        y: 5.6,
      },
      {
        fontFamily: 'Fira Code',
        fontSizePt: 7.1,
        fontWeight: 700,
        height: 12.8,
        horizontalAlign: 'left',
        kind: 'text',
        text: (value) => `⌫ ${value}`,
        verticalAlign: 'center',
        width: 36,
        x: 7.2,
        y: 49.6,
      },
    ],
    field: {
      defaultValue: '100230',
      helper: 'Digits only. The QR code links to i.bksp.in/{number}.',
      inputMode: 'numeric',
      label: 'Inventory number',
      maxLength: 12,
      placeholder: '100230',
      sanitize: digitsOnly,
    },
    id: 'inventory',
    kind: 'layout',
    lengthPt: 69.6,
    marginAcrossPt: 3.2,
    orientation: 'portrait',
    paperWidthPt: 51.2,
    sourceLayout: 're/our layouts/bksp-inventory-label.lbx',
    title: 'Inventory',
  },
  {
    designMediaWidthMm: 18,
    elements: [
      {
        height: 44.8,
        kind: 'image',
        src: '/layouts/help-label.png',
        width: 50.8,
        x: 5.6,
        y: 3.2,
      },
      {
        data: (value) => value,
        errorCorrection: 'M',
        height: 39.6,
        kind: 'qr',
        paddingModules: 2,
        width: 39.6,
        x: 61.6,
        y: 5.2,
      },
    ],
    field: {
      defaultValue: 'https://go.bksp.in/peetouch',
      helper: 'QR code on the help label. The image comes from the layout.',
      inputMode: 'text',
      label: 'Link in the QR code',
      maxLength: 200,
      placeholder: 'https://go.bksp.in/peetouch',
      sanitize: null,
    },
    id: 'help',
    kind: 'layout',
    lengthPt: 106.8,
    marginAcrossPt: 3.2,
    orientation: 'landscape',
    paperWidthPt: 51.2,
    sourceLayout: 're/our layouts/help-label.lbx',
    title: 'Help',
  },
]

export function getTemplateById (id: string): LabelTemplate {
  const template = LABEL_TEMPLATES.find((candidate) => candidate.id === id)
  if (!template) {
    throw new Error(`Unknown label template: ${id}`)
  }
  return template
}
