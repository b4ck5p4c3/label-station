'use client'

import { useMutation, useQuery, useQueryClient } from '@tanstack/react-query'
import { useEffect, useState } from 'react'

import { fetchPrinterStatus, PRINTER_STATUS_QUERY_KEY, sendPrintBitmap } from '@/lib/api/client'
import { renderTemplateBitmap } from '@/lib/labels/render'
import { getTemplateById, LABEL_TEMPLATES, type LabelTemplate } from '@/lib/labels/templates'

const STATUS_REFETCH_INTERVAL_MS = 3000

export interface ErrorDialogState {
  message: string
  title: string
}

export interface Mismatch {
  designed: number
  installed: number
}

export type PrintButtonState = 'checking' | 'confirm' | 'ready' | 'unavailable'

export interface PrintButtonView {
  disabled: boolean
  state: PrintButtonState
}

interface PrintVariables {
  printableWidthPx: number
  templateId: string
  value: string
}

export function useLabelPrinter () {
  const [activeTemplateId, setActiveTemplateId] = useState('text')
  const [values, setValues] = useState<Record<string, string>>(createInitialValues)
  const [armedSignature, setArmedSignature] = useState<null | string>(null)
  const [errorDialog, setErrorDialog] = useState<ErrorDialogState | null>(null)
  const [successMessage, setSuccessMessage] = useState<null | string>(null)
  const [awaitingReadySince, setAwaitingReadySince] = useState<null | number>(null)

  const activeTemplate: LabelTemplate = getTemplateById(activeTemplateId)
  const value = values[activeTemplate.id] ?? ''
  const queryClient = useQueryClient()

  const printMutation = useMutation({
    mutationFn: async (variables: PrintVariables) => {
      const template = getTemplateById(variables.templateId)
      const bitmap = await renderTemplateBitmap(template, variables.value, variables.printableWidthPx)
      return sendPrintBitmap(bitmap.bytes)
    },
    onError: (error) => {
      setSuccessMessage(null)
      setAwaitingReadySince(null)
      setErrorDialog({ message: getErrorMessage(error), title: 'Print error' })
      void queryClient.invalidateQueries({ queryKey: PRINTER_STATUS_QUERY_KEY })
    },
    onSuccess: () => {
      setArmedSignature(null)
      setSuccessMessage('Label sent to printer')
      setAwaitingReadySince(Date.now())
    },
  })

  const statusQuery = useQuery({
    queryFn: fetchPrinterStatus,
    queryKey: PRINTER_STATUS_QUERY_KEY,
    refetchInterval: printMutation.isPending ? false : STATUS_REFETCH_INTERVAL_MS,
  })

  useEffect(() => {
    if (successMessage === null) {
      return
    }
    const timeout = setTimeout(() => {
      setSuccessMessage(null)
    }, 2000)
    return () => {
      clearTimeout(timeout)
    }
  }, [successMessage])

  const isStatusError = statusQuery.isError && !printMutation.isPending && !statusQuery.isFetching
  const printerStatus = isStatusError ? undefined : statusQuery.data
  const isPrinterConnected = printerStatus?.connected === true && printerStatus.printableWidthPx > 0
  const previewMediaWidthMm =
    printerStatus?.connected === true && printerStatus.mediaWidthMm > 0 ? printerStatus.mediaWidthMm : 18

  let mismatch: Mismatch | null = null
  let confirmationSignature: null | string = null
  if (
    activeTemplate.kind === 'layout' &&
    printerStatus?.connected === true &&
    printerStatus.printableWidthPx > 0 &&
    printerStatus.mediaWidthMm !== activeTemplate.designMediaWidthMm
  ) {
    mismatch = { designed: activeTemplate.designMediaWidthMm, installed: printerStatus.mediaWidthMm }
    confirmationSignature = `${activeTemplate.id}|${value}|${printerStatus.mediaWidthMm}|${printerStatus.printableWidthPx}`
  }

  const isArmed = confirmationSignature !== null && armedSignature === confirmationSignature
  const isValueEmpty = value.trim().length === 0
  const isPrintPending = printMutation.isPending
  const isStatusFresh = awaitingReadySince !== null && statusQuery.dataUpdatedAt > awaitingReadySince
  const isStatusFailed = awaitingReadySince !== null && statusQuery.isError &&
    statusQuery.errorUpdatedAt > awaitingReadySince
  const isStatusReady = isStatusFresh &&
    statusQuery.data?.connected === true &&
    statusQuery.data.printableWidthPx > 0 &&
    statusQuery.data.phaseType === 0
  const isAwaitingPrinterReady = awaitingReadySince !== null && !isStatusReady && !isStatusFailed

  let buttonState: PrintButtonState = 'ready'
  if (statusQuery.isPending) {
    buttonState = 'checking'
  } else if (!isPrinterConnected || isPrintPending || isAwaitingPrinterReady) {
    buttonState = 'unavailable'
  } else if (isArmed) {
    buttonState = 'confirm'
  }

  const isButtonDisabled = isValueEmpty || buttonState === 'checking' || buttonState === 'unavailable'

  function handleTemplateChange (nextTemplateId: string) {
    setActiveTemplateId(nextTemplateId)
    setArmedSignature(null)
    setSuccessMessage(null)
    printMutation.reset()
  }

  function handleValueChange (nextValue: string) {
    const sanitized = activeTemplate.field.sanitize ? activeTemplate.field.sanitize(nextValue) : nextValue
    setValues((current) => ({ ...current, [activeTemplate.id]: sanitized.slice(0, activeTemplate.field.maxLength) }))
    setArmedSignature(null)
    setSuccessMessage(null)
    printMutation.reset()
  }

  function handlePrint () {
    const printableWidthPx = printerStatus?.printableWidthPx
    if (
      !isPrinterConnected ||
      isValueEmpty ||
      isPrintPending ||
      isAwaitingPrinterReady ||
      printableWidthPx === undefined ||
      printableWidthPx <= 0
    ) {
      return
    }

    if (confirmationSignature !== null && armedSignature !== confirmationSignature) {
      setArmedSignature(confirmationSignature)
      return
    }

    setArmedSignature(null)
    setSuccessMessage(null)
    printMutation.mutate({ printableWidthPx, templateId: activeTemplate.id, value })
  }

  const printButton: PrintButtonView = {
    disabled: isButtonDisabled,
    state: buttonState,
  }

  return {
    activeTemplate,
    errorDialog,
    mediaWidthMm: previewMediaWidthMm,
    mismatch,
    onDismissError: () => {
      setErrorDialog(null)
    },
    onPrint: handlePrint,
    onTemplateChange: handleTemplateChange,
    onValueChange: handleValueChange,
    printButton,
    successMessage,
    templates: LABEL_TEMPLATES,
    value,
  }
}

function createInitialValues (): Record<string, string> {
  return Object.fromEntries(LABEL_TEMPLATES.map((template) => [template.id, template.field.defaultValue]))
}

function getErrorMessage (error: unknown): string {
  return error instanceof Error && error.message.length > 0 ? error.message : 'An unknown error occurred'
}
