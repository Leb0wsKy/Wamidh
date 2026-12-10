import { afterEach, describe, expect, it, vi } from 'vitest'
import { BASE, fakeStation, status } from './fakeStation'
import { findStation, getPhoto, getStatus, normaliseStation } from './stationApi'

afterEach(() => vi.unstubAllGlobals())

describe('station client', () => {
  it('normalises a typed address', () => {
    expect(normaliseStation(' 172.20.10.3/ ')).toBe('http://172.20.10.3')
    expect(normaliseStation('http://192.168.4.1')).toBe('http://192.168.4.1')
    expect(normaliseStation('')).toBe('')
  })

  it('finds the station among the candidates tried at once', async () => {
    fakeStation(status(), 'http://172.20.10.4')
    const found = await findStation(
      ['http://192.168.4.1', 'http://172.20.10.3', 'http://172.20.10.4'],
      1000,
    )
    expect(found).toBe('http://172.20.10.4')
  })

  it('returns null when no candidate answers', async () => {
    fakeStation(status(), 'http://10.9.9.9')
    expect(await findStation(['http://192.168.4.1'], 1000)).toBeNull()
  })

  it('refuses a web server that is not a Wamidh station', async () => {
    vi.stubGlobal(
      'fetch',
      vi.fn().mockResolvedValue({ ok: true, status: 200, json: () => Promise.resolve({ hi: 1 }) }),
    )
    await expect(getStatus(BASE, 1000)).rejects.toThrow('not a Wamidh station')
  })

  it('turns the photo into a data URL for <img>', async () => {
    fakeStation(status())
    expect(await getPhoto(BASE, 1, 1000)).toBe('data:image/jpeg;base64,/9j/AAAA')
  })
})
