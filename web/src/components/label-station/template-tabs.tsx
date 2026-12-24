import type { LabelTemplate } from '@/lib/labels/templates'

import { TabsList, TabsTrigger } from '@/components/ui/tabs'

import { TemplateIcon } from './template-icon'

interface TemplateTabsListProperties {
  templates: LabelTemplate[]
  value: string
}

export function TemplateTabsList ({ templates, value }: TemplateTabsListProperties) {
  const activeIndex = Math.max(
    0,
    templates.findIndex((template) => template.id === value)
  )

  return (
    <TabsList
      className='grid w-full gap-0 rounded-full'
      style={{ gridTemplateColumns: `repeat(${templates.length}, minmax(0, 1fr))` }}
    >
      <span
        aria-hidden
        className='pointer-events-none absolute inset-y-1 left-1 rounded-full bg-white shadow-sm ring-1 ring-black/5 transition-transform duration-300 ease-out'
        style={{
          transform: `translateX(${activeIndex * 100}%)`,
          width: `calc((100% - 0.5rem) / ${templates.length})`,
        }}
      />
      {templates.map((template) => (
        <TabsTrigger className='relative z-10 h-9 text-neutral-600 hover:text-neutral-950' key={template.id} value={template.id}>
          <TemplateIcon template={template} />
          <span>{template.title}</span>
        </TabsTrigger>
      ))}
    </TabsList>
  )
}
