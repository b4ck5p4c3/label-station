import '@fontsource/barlow/700.css'
import '@fontsource/fira-code/700.css'
import '@fontsource/noto-sans-symbols-2/400.css'

import type { Metadata } from 'next'
import type { ReactNode } from 'react'

import { AppQueryClientProvider } from '@/components/app-query-client-provider'

import './globals.css'

export const metadata: Metadata = {
  description: 'Печать наклеек на Brother P-touch через LabelStation',
  title: 'LabelStation',
}

export default function RootLayout ({ children }: Readonly<{ children: ReactNode }>) {
  return (
    <html lang='ru'>
      <body className='min-h-screen bg-neutral-100 text-foreground antialiased'>
        <AppQueryClientProvider>{children}</AppQueryClientProvider>
      </body>
    </html>
  )
}
