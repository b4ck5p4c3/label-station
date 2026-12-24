import { AlertTriangle } from 'lucide-react'

import type { ErrorDialogState } from '@/hooks/use-label-printer'

import { Button } from '@/components/ui/button'
import { Dialog, DialogContent, DialogDescription, DialogFooter, DialogHeader, DialogTitle } from '@/components/ui/dialog'

interface ErrorDialogProperties {
  error: ErrorDialogState | null
  onClose: () => void
}

export function ErrorDialog ({ error, onClose }: ErrorDialogProperties) {
  return (
    <Dialog
      onOpenChange={(open) => {
        if (!open) {
          onClose()
        }
      }}
      open={error !== null}
    >
      <DialogContent className='border-red-600/40'>
        <DialogHeader>
          <div className='mb-2 flex h-11 w-11 items-center justify-center rounded-full bg-red-600 text-white'>
            <AlertTriangle className='h-5 w-5' />
          </div>
          <DialogTitle>{error?.title ?? 'Ошибка'}</DialogTitle>
          <DialogDescription className='whitespace-pre-line text-sm leading-relaxed text-neutral-600'>
            {error?.message ?? ''}
          </DialogDescription>
        </DialogHeader>
        <DialogFooter>
          <Button onClick={onClose} type='button'>
            Понятно
          </Button>
        </DialogFooter>
      </DialogContent>
    </Dialog>
  )
}
