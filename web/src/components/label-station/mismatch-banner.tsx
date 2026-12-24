import { AlertTriangle } from 'lucide-react'

import type { Mismatch } from '@/hooks/use-label-printer'

interface MismatchBannerProperties {
  mismatch: Mismatch | null
}

export function MismatchBanner ({ mismatch }: MismatchBannerProperties) {
  if (!mismatch) {
    return null
  }

  return (
    <div className='flex items-start gap-2 rounded-lg border-2 border-amber-500 bg-amber-100 px-3 py-2.5 text-sm font-medium text-amber-950'>
      <AlertTriangle className='mt-0.5 h-4 w-4 shrink-0 text-amber-600' />
      <span>
        The printer has {mismatch.installed} mm tape loaded, but the layout is designed for {mismatch.designed} mm.
        Printing will require confirmation with a second press.
      </span>
    </div>
  )
}
