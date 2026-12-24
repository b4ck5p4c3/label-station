import createClient from 'openapi-fetch'

import type { paths } from './types'

const DEFAULT_BASE_URL = 'http://labelstation.local'
const STATUS_REQUEST_TIMEOUT_MS = 2000

export const PRINTER_STATUS_QUERY_KEY = ['peetouch-status'] as const

export interface PrinterStatus {
  connected: boolean
  dpi: number
  mediaWidthMm: number
  printableWidthPx: number
}

export interface PrintResult {
  cut: boolean
  lengthPx: number
  printed: boolean
  widthPx: number
}

function describeHttpError (status: number): string {
  switch (status) {
    case 400: {
      return 'Принтер отклонил данные печати. Проверьте содержимое наклейки и ширину ленты.'
    }
    case 408: {
      return 'Принтер не получил данные вовремя. Попробуйте ещё раз.'
    }
    case 413: {
      return 'Наклейка слишком большая для отправки: превышен лимит 64 КБ.'
    }
    case 414: {
      return 'Слишком длинный запрос к принтеру.'
    }
    case 415: {
      return 'Принтер не принял формат данных печати.'
    }
    case 502: {
      return 'Ошибка передачи данных на P-touch.'
    }
    case 503: {
      return 'P-touch недоступен.'
    }
    case 504: {
      return 'P-touch занят или не отвечает. Попробуйте ещё раз.'
    }
    default: {
      return `Ошибка LabelStation (HTTP ${status}).`
    }
  }
}

function getBaseUrl (): string {
  const configured = process.env.NEXT_PUBLIC_LABEL_STATION_URL?.trim()
  if (!configured) {
    return DEFAULT_BASE_URL
  }
  return configured === '/' ? '' : configured.replace(/\/+$/, '')
}

function getClient () {
  return createClient<paths>({ baseUrl: getBaseUrl() })
}

const DISCONNECTED_STATUS: PrinterStatus = {
  connected: false,
  dpi: 180,
  mediaWidthMm: 0,
  printableWidthPx: 0,
}

export async function fetchPrinterStatus (): Promise<PrinterStatus> {
  let response: Awaited<ReturnType<typeof requestStatus>>
  try {
    response = await requestStatus()
  } catch {
    throw new Error('Не удалось связаться с LabelStation. Проверьте, что устройство доступно в сети.')
  }

  if (response.response.status === 503) {
    return DISCONNECTED_STATUS
  }

  if (response.data?.connected) {
    return {
      connected: true,
      dpi: response.data.dpi ?? 180,
      mediaWidthMm: response.data.media_width_mm ?? 0,
      printableWidthPx: response.data.printable_width_px ?? 0,
    }
  }

  if (response.response.ok) {
    return DISCONNECTED_STATUS
  }

  throw new Error(describeHttpError(response.response.status))
}

export async function sendPrintBitmap (bytes: Uint8Array): Promise<PrintResult> {
  let response: Awaited<ReturnType<typeof requestPrint>>
  try {
    response = await requestPrint(bytes)
  } catch {
    throw new Error('Не удалось связаться с LabelStation. Проверьте, что устройство доступно в сети.')
  }

  if (response.data?.printed) {
    return {
      cut: response.data.cut ?? false,
      lengthPx: response.data.length_px ?? 0,
      printed: true,
      widthPx: response.data.width_px ?? 0,
    }
  }

  throw new Error(describeHttpError(response.response.status))
}

function requestPrint (bytes: Uint8Array) {
  return getClient().POST('/peetouch/print', {
    body: bytes as unknown as string,
    bodySerializer: (body) => body as BodyInit,
    headers: { 'Content-Type': 'application/octet-stream' },
    params: { query: { format: 'bitmap' } },
  })
}

async function requestStatus () {
  const controller = new AbortController()
  const timeout = setTimeout(() => {
    controller.abort()
  }, STATUS_REQUEST_TIMEOUT_MS)
  try {
    return await getClient().GET('/peetouch/status', { signal: controller.signal })
  } finally {
    clearTimeout(timeout)
  }
}
