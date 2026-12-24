'use client'

import { LabelPreview } from '@/components/label-preview'
import { Tabs, TabsContent } from '@/components/ui/tabs'
import { useLabelPrinter } from '@/hooks/use-label-printer'

import { ErrorDialog } from './error-dialog'
import { MismatchBanner } from './mismatch-banner'
import { PrintForm } from './print-form'
import { TemplateSelect } from './template-select'
import { TemplateTabsList } from './template-tabs'

export function LabelStationPage () {
  const {
    activeTemplate,
    errorDialog,
    mediaWidthMm,
    mismatch,
    onDismissError,
    onPrint,
    onTemplateChange,
    onValueChange,
    printButton,
    successMessage,
    templates,
    value,
  } = useLabelPrinter()

  return (
    <main className='mx-auto flex min-h-screen w-full max-w-3xl flex-col gap-3 px-2 py-3 sm:gap-4 sm:px-6 sm:py-6'>
      <Tabs className='w-full' onValueChange={onTemplateChange} value={activeTemplate.id}>
        <div className='sm:hidden'>
          <TemplateSelect onValueChange={onTemplateChange} templates={templates} value={activeTemplate.id} />
        </div>
        <div className='hidden sm:block'>
          <TemplateTabsList templates={templates} value={activeTemplate.id} />
        </div>

        <TabsContent className='mt-3 space-y-3 focus-visible:ring-0 sm:mt-4 sm:space-y-4' value={activeTemplate.id}>
          <LabelPreview mediaWidthMm={mediaWidthMm} template={activeTemplate} value={value} />
          <MismatchBanner mismatch={mismatch} />
          <PrintForm
            field={activeTemplate.field}
            onPrint={onPrint}
            onValueChange={onValueChange}
            printButton={printButton}
            successMessage={successMessage}
            value={value}
          />
        </TabsContent>
      </Tabs>

      <ErrorDialog error={errorDialog} onClose={onDismissError} />
    </main>
  )
}
