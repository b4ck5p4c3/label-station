import type { ReactNode } from 'react'

import { AlertTriangle, CheckCircle2, Loader2, Printer, WifiOff } from 'lucide-react'

import type { PrintButtonState, PrintButtonView } from '@/hooks/use-label-printer'
import type { LayoutField } from '@/lib/labels/templates'

import { Button } from '@/components/ui/button'
import { Textarea } from '@/components/ui/textarea'

interface ButtonContent {
  icon: ReactNode
  label: string
  variant: 'default' | 'warning'
}

interface PrintFormProperties {
  field: LayoutField
  onPrint: () => void
  onValueChange: (value: string) => void
  printButton: PrintButtonView
  successMessage: null | string
  value: string
}

export function PrintForm ({
  field,
  onPrint,
  onValueChange,
  printButton,
  successMessage,
  value,
}: PrintFormProperties) {
  const buttonContent = getButtonContent(printButton.state)

  return (
    <div className='space-y-2'>
      <label className='block text-sm font-medium' htmlFor='label-value'>
        {field.label}
      </label>
      <Textarea
        autoComplete='off'
        className='min-h-[140px] resize-y border-neutral-400 bg-white font-mono text-base shadow-none sm:min-h-[160px]'
        id='label-value'
        inputMode={field.inputMode}
        maxLength={field.maxLength}
        onChange={(event) => {
          onValueChange(event.target.value)
        }}
        placeholder={field.placeholder}
        rows={4}
        spellCheck={false}
        value={value}
      />
      {field.helper ? <p className='text-xs text-muted-foreground'>{field.helper}</p> : null}
      <div className='flex flex-col gap-2 pt-2'>
        <Button
          className='w-full'
          disabled={printButton.disabled}
          onClick={onPrint}
          size='lg'
          type='button'
          variant={buttonContent.variant}
        >
          {buttonContent.icon}
          {buttonContent.label}
        </Button>
        {successMessage
          ? (
              <p className='flex items-center justify-center gap-1.5 text-center text-sm font-medium text-emerald-800'>
                <CheckCircle2 className='h-4 w-4 text-emerald-600' />
                {successMessage}
              </p>
            )
          : null}
      </div>
    </div>
  )
}

function getButtonContent (state: PrintButtonState): ButtonContent {
  switch (state) {
    case 'checking': {
      return {
        icon: <Loader2 className='h-4 w-4 animate-spin' />,
        label: 'Checking P-touch…',
        variant: 'default',
      }
    }
    case 'confirm': {
      return {
        icon: <AlertTriangle className='h-4 w-4' />,
        label: 'Confirm print with a different tape type',
        variant: 'warning',
      }
    }
    case 'printing': {
      return {
        icon: <Loader2 className='h-4 w-4 animate-spin' />,
        label: 'Printing…',
        variant: 'default',
      }
    }
    case 'unavailable': {
      return {
        icon: <WifiOff className='h-4 w-4' />,
        label: 'P-touch unavailable',
        variant: 'default',
      }
    }
    default: {
      return {
        icon: <Printer className='h-4 w-4' />,
        label: 'Print',
        variant: 'default',
      }
    }
  }
}
