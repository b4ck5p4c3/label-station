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
      return 'The printer rejected the print data. Check the label content and tape width.'
    }
    case 408: {
      return 'The printer did not receive the data in time. Please try again.'
    }
    case 413: {
      return 'The label is too large to send: it exceeds the 64 KB limit.'
    }
    case 414: {
      return 'The request to the printer is too long.'
    }
    case 415: {
      return 'The printer did not accept the print data format.'
    }
    case 502: {
      return 'Error sending data to P-touch.'
    }
    case 503: {
      return 'P-touch is unavailable.'
    }
    case 504: {
      return 'P-touch is busy or not responding. Please try again.'
    }
    default: {
      return `LabelStation error (HTTP ${status}).`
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
    throw new Error('Could not connect to LabelStation. Check that the device is available on the network.')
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
    throw new Error('Could not connect to LabelStation. Check that the device is available on the network.')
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
