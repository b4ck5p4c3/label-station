'use client'

import { useEffect, useLayoutEffect, useRef, useState } from 'react'

import type { LabelTemplate } from '@/lib/labels/templates'

import {
  formatLabelSize,
  measureLabelSizeMm,
  preloadLayoutImages,
  renderLayoutPreview,
  renderTextTapePreview,
  waitForFonts,
} from '@/lib/labels/render'

interface LabelPreviewProperties {
  mediaWidthMm: number
  template: LabelTemplate
  value: string
}

const useCanvasLayoutEffect = typeof window === 'undefined' ? useEffect : useLayoutEffect

export function LabelPreview ({ mediaWidthMm, template, value }: LabelPreviewProperties) {
  const canvasReference = useRef<HTMLCanvasElement | null>(null)
  const scrollContainerReference = useRef<HTMLDivElement | null>(null)
  const [assetRevision, setAssetRevision] = useState(0)
  const [fontsReady, setFontsReady] = useState(false)
  const [sizeLabel, setSizeLabel] = useState('')
  const [renderError, setRenderError] = useState<null | string>(null)

  useEffect(() => {
    let isActive = true
    void waitForFonts().then(() => {
      if (isActive) {
        setFontsReady(true)
      }
    })
    return () => {
      isActive = false
    }
  }, [])

  useEffect(() => {
    if (template.kind !== 'layout') {
      return
    }

    let isActive = true
    void preloadLayoutImages(template)
      .then((loaded) => {
        if (isActive && loaded) {
          setAssetRevision((revision) => revision + 1)
        }
      })
      .catch((error: unknown) => {
        if (isActive) {
          setRenderError(getRenderError(error))
        }
      })

    return () => {
      isActive = false
    }
  }, [template])

  useCanvasLayoutEffect(() => {
    try {
      const pixelRatio = window.devicePixelRatio > 1 ? Math.min(window.devicePixelRatio, 3) : 1
      const source =
        template.kind === 'text-tape'
          ? renderTextTapePreview(value, mediaWidthMm, pixelRatio)
          : renderLayoutPreview(template, value, pixelRatio)
      const target = canvasReference.current
      if (!target) {
        return
      }
      copyCanvas(source, target, pixelRatio)
      if (template.kind === 'text-tape' && scrollContainerReference.current) {
        const container = scrollContainerReference.current
        container.scrollLeft = container.scrollWidth
      }
      setSizeLabel(formatLabelSize(measureLabelSizeMm(template, value, mediaWidthMm)))
      setRenderError(null)
    } catch (error) {
      setRenderError(getRenderError(error))
    }
  }, [assetRevision, fontsReady, mediaWidthMm, template, value])

  const canvasClassName =
    template.kind === 'text-tape'
      ? 'mx-auto block max-w-none shrink-0 rounded-md border border-neutral-300 bg-white shadow-sm'
      : 'block h-auto max-w-full rounded-md border border-neutral-300 bg-white shadow-sm'

  return (
    <div className='flex w-full flex-col items-center gap-2'>
      {renderError
        ? (
            <p className='py-8 text-sm text-destructive'>{renderError}</p>
          )
        : (template.kind === 'text-tape'
            ? (
                <div className='w-full overflow-x-auto py-1' ref={scrollContainerReference}>
                  <canvas className={canvasClassName} ref={canvasReference} />
                </div>
              )
            : (
                <div className='flex w-full justify-center overflow-x-auto py-1'>
                  <canvas className={canvasClassName} ref={canvasReference} />
                </div>
              ))}
      {!renderError && sizeLabel
        ? (
            <p className='text-center text-xs tabular-nums text-muted-foreground'>{sizeLabel}</p>
          )
        : null}
    </div>
  )
}

function copyCanvas (source: HTMLCanvasElement, target: HTMLCanvasElement, pixelRatio: number): void {
  target.width = source.width
  target.height = source.height
  target.style.width = `${source.width / pixelRatio}px`
  target.style.height = 'auto'
  const context = target.getContext('2d')
  if (!context) {
    throw new Error('Canvas 2D is not available in this browser')
  }
  context.clearRect(0, 0, target.width, target.height)
  context.drawImage(source, 0, 0)
}

function getRenderError (error: unknown): string {
  return error instanceof Error ? error.message : 'Failed to render the preview'
}
