import { HelpCircle, Package, QrCode, Type } from 'lucide-react'

import type { LabelTemplate } from '@/lib/labels/templates'

interface TemplateIconProperties {
  template: LabelTemplate
}

export function TemplateIcon ({ template }: TemplateIconProperties) {
  switch (template.id) {
    case 'help': {
      return <HelpCircle className='h-4 w-4' />
    }
    case 'inventory': {
      return <Package className='h-4 w-4' />
    }
    case 'qr': {
      return <QrCode className='h-4 w-4' />
    }
    case 'text': {
      return <Type className='h-4 w-4' />
    }
    default: {
      return null
    }
  }
}
