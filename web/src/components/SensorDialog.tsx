import { useEffect, useRef } from 'react'
import { createPortal } from 'react-dom'
import type { SensorNode } from '../api/types'
import { SensorDetails } from './SensorDetails'

interface Props {
  /** the sensor to show; null keeps the dialog closed */
  node: SensorNode | null
  now: number
  onClose: () => void
}

/**
 * A sensor's details in a dialog over the whole screen, not a map popup: the map no longer pans
 * to fit it, and it scrolls on its own on a small phone screen. Closed by its ×, Escape, or a
 * tap outside the card. It re-renders with each live reading, like the popup did.
 */
export function SensorDialog({ node, now, onClose }: Props) {
  const card = useRef<HTMLDivElement>(null)
  const open = node !== null

  useEffect(() => {
    if (!open) return
    const onKey = (e: KeyboardEvent) => {
      if (e.key === 'Escape') onClose()
    }
    document.addEventListener('keydown', onKey)
    return () => document.removeEventListener('keydown', onKey)
  }, [open, onClose])

  // Keyboard focus moves into the dialog when it opens, and back where it was when it closes.
  useEffect(() => {
    if (!open) return
    const before = document.activeElement as HTMLElement | null
    card.current?.focus()
    return () => before?.focus?.()
  }, [open])

  if (!node) return null
  return createPortal(
    <div
      data-testid="sensor-dialog-backdrop"
      className="fixed inset-0 z-[2000] grid place-items-center bg-ink/40 p-4"
      onClick={(e) => {
        if (e.target === e.currentTarget) onClose()
      }}
    >
      <div
        ref={card}
        role="dialog"
        aria-modal="true"
        aria-labelledby="sensor-dialog-title"
        tabIndex={-1}
        className="max-h-[calc(100dvh-2rem)] w-full max-w-sm overflow-y-auto overscroll-contain rounded-lg bg-surface shadow-xl outline-none"
      >
        <SensorDetails node={node} now={now} onClose={onClose} titleId="sensor-dialog-title" />
      </div>
    </div>,
    document.body,
  )
}
