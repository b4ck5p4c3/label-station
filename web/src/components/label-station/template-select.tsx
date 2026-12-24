'use client'

import * as SelectPrimitive from '@radix-ui/react-select'
import { Check, ChevronDown } from 'lucide-react'

import type { LabelTemplate } from '@/lib/labels/templates'

import { TemplateIcon } from './template-icon'

interface TemplateSelectProperties {
  onValueChange: (templateId: string) => void
  templates: LabelTemplate[]
  value: string
}

export function TemplateSelect ({ onValueChange, templates, value }: TemplateSelectProperties) {
  const selectedTemplate = templates.find((template) => template.id === value) ?? templates[0]

  return (
    <SelectPrimitive.Root onValueChange={onValueChange} value={value}>
      <SelectPrimitive.Trigger
        aria-label='Label template'
        className='flex h-11 w-full items-center justify-between gap-2 rounded-full border border-neutral-400 bg-white px-4 text-sm font-medium shadow-sm transition-colors hover:border-neutral-500 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring data-[state=open]:border-neutral-500'
      >
        <span className='flex min-w-0 items-center gap-2'>
          {selectedTemplate ? <TemplateIcon template={selectedTemplate} /> : null}
          <SelectPrimitive.Value placeholder='Template' />
        </span>
        <SelectPrimitive.Icon asChild>
          <ChevronDown className='h-4 w-4 shrink-0 text-muted-foreground' />
        </SelectPrimitive.Icon>
      </SelectPrimitive.Trigger>

      <SelectPrimitive.Portal>
        <SelectPrimitive.Content
          className='z-50 min-w-[var(--radix-select-trigger-width)] overflow-hidden rounded-xl border border-neutral-300 bg-white p-1 shadow-lg data-[state=closed]:animate-out data-[state=closed]:fade-out-0 data-[state=closed]:zoom-out-95 data-[state=open]:animate-in data-[state=open]:fade-in-0 data-[state=open]:zoom-in-95'
          position='popper'
          sideOffset={6}
        >
          <SelectPrimitive.Viewport>
            {templates.map((template) => (
              <SelectPrimitive.Item
                className='relative flex w-full cursor-pointer select-none items-center gap-2 rounded-lg py-2 pl-3 pr-8 text-sm font-medium text-neutral-700 outline-none transition-colors focus:bg-neutral-100 focus:text-neutral-950 data-[state=checked]:bg-neutral-100 data-[state=checked]:text-neutral-950'
                key={template.id}
                value={template.id}
              >
                <TemplateIcon template={template} />
                <SelectPrimitive.ItemText>{template.title}</SelectPrimitive.ItemText>
                <SelectPrimitive.ItemIndicator className='absolute right-2 inline-flex items-center'>
                  <Check className='h-4 w-4' />
                </SelectPrimitive.ItemIndicator>
              </SelectPrimitive.Item>
            ))}
          </SelectPrimitive.Viewport>
        </SelectPrimitive.Content>
      </SelectPrimitive.Portal>
    </SelectPrimitive.Root>
  )
}
