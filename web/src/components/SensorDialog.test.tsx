import { fireEvent, render, screen } from '@testing-library/react'
import { describe, expect, it, vi } from 'vitest'
import type { SensorNode } from '../api/types'
import i18n from '../i18n'
import { SensorDialog } from './SensorDialog'

const NOW = Date.parse('2026-07-20T14:00:00Z')
const node = {
  id: 3,
  lat: 36.78,
  lon: 8.69,
  state: 'FIRE',
  last_seen: '2026-07-20T13:59:00Z',
  battery_v: 3.9,
  gateway_id: 1,
  readings: { temp_c: 48.2, rh_pct: 14, gas_ratio: 0.41, flame: true, fire_prob: 0.93 },
} as unknown as SensorNode

describe('SensorDialog', () => {
  it('shows nothing while no sensor is selected', () => {
    render(<SensorDialog node={null} now={NOW} onClose={() => {}} />)
    expect(screen.queryByRole('dialog')).toBeNull()
  })

  it('opens as a dialog named after the sensor, with the focus inside', () => {
    render(<SensorDialog node={node} now={NOW} onClose={() => {}} />)
    const dialog = screen.getByRole('dialog')
    expect(dialog).toHaveAttribute('aria-modal', 'true')
    expect(dialog).toHaveAccessibleName(/3/)
    expect(dialog).toHaveFocus()
  })

  it('closes with its ×, Escape, or a tap outside the card, not inside it', () => {
    const onClose = vi.fn()
    render(<SensorDialog node={node} now={NOW} onClose={onClose} />)

    fireEvent.click(screen.getByRole('dialog'))
    expect(onClose).not.toHaveBeenCalled()

    fireEvent.click(screen.getByRole('button', { name: i18n.t('popup.close') }))
    fireEvent.keyDown(document, { key: 'Escape' })
    fireEvent.click(screen.getByTestId('sensor-dialog-backdrop'))
    expect(onClose).toHaveBeenCalledTimes(3)
  })
})
