import { render, screen } from '@testing-library/react'
import userEvent from '@testing-library/user-event'
import { afterEach, describe, expect, it, vi } from 'vitest'
import i18n from '../i18n'
import { fakeStation, status } from './fakeStation'
import { StationSetup } from './StationSetup'

afterEach(() => vi.unstubAllGlobals())

const CANDIDATES = ['http://192.168.4.1', 'http://172.20.10.2']

describe('StationSetup', () => {
  it('finds the station on its own', async () => {
    fakeStation(status(), 'http://172.20.10.2')
    const onFound = vi.fn()
    render(<StationSetup onFound={onFound} candidates={CANDIDATES} />)
    await vi.waitFor(() => expect(onFound).toHaveBeenCalledWith('http://172.20.10.2'))
  })

  it('asks for the address when nothing answers, and checks it', async () => {
    fakeStation(status(), 'http://10.0.0.7')
    const onFound = vi.fn()
    render(<StationSetup onFound={onFound} candidates={CANDIDATES} />)

    expect(await screen.findByText(i18n.t('stationApp.notFound'))).toBeInTheDocument()
    await userEvent.type(screen.getByRole('textbox'), '10.0.0.7')
    await userEvent.click(screen.getByRole('button', { name: i18n.t('stationApp.connect') }))
    await vi.waitFor(() => expect(onFound).toHaveBeenCalledWith('http://10.0.0.7'))
  })
})
