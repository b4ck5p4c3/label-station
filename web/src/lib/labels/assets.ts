import type { ImageElement, LayoutTemplate } from './templates'

const imagePromises = new Map<string, Promise<HTMLImageElement>>()
const loadedImages = new Map<string, HTMLImageElement>()

export function getLoadedImage (source: string): HTMLImageElement | null {
  return loadedImages.get(source) ?? null
}

export function preloadImage (source: string): Promise<HTMLImageElement> {
  const cached = imagePromises.get(source)
  if (cached) {
    return cached
  }

  const promise = new Promise<HTMLImageElement>((resolve, reject) => {
    const image = new Image()

    image.addEventListener(
      'load',
      () => {
        loadedImages.set(source, image)
        resolve(image)
      },
      { once: true }
    )

    image.addEventListener(
      'error',
      () => {
        imagePromises.delete(source)
        reject(new Error(`Не удалось загрузить изображение ${source}`))
      },
      { once: true }
    )

    image.src = source
  })

  imagePromises.set(source, promise)
  return promise
}

export async function preloadLayoutImages (template: LayoutTemplate): Promise<number> {
  const sources = new Set(
    template.elements
      .filter((element): element is ImageElement => element.kind === 'image')
      .map((element) => element.src)
  )
  const missingSources = [...sources].filter((source) => !loadedImages.has(source))

  await Promise.all(missingSources.map(async (source) => preloadImage(source)))
  return missingSources.length
}

export async function waitForFonts (): Promise<void> {
  if (typeof document === 'undefined' || !('fonts' in document)) {
    return
  }

  await Promise.allSettled([
    document.fonts.load('700 20px "Fira Code"'),
    document.fonts.load('400 20px "Noto Sans Symbols 2"'),
    document.fonts.load('700 20px "Barlow"'),
    document.fonts.ready,
  ])
}
