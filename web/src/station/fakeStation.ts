// Test helper: a fake station ESP32 answering like firmware/wamidh_station (GET /api/status,
// GET /api/photo, POST /api/ack, POST /api/close).
import { vi } from 'vitest'
import type { StationNode, StationStatus } from './stationApi'

export const BASE = 'http://192.168.4.1'

export function node(over: Partial<StationNode> = {}): StationNode {
  return {
    id: 1,
    state: 'NORMAL',
    age_s: 3,
    gas_ratio: 1.0,
    temp_c: 24.5,
    rh_pct: 55,
    flame: false,
    fire_prob: 0.02,
    battery_v: 3.9,
    rssi: -48,
    received: 120,
    lost: 0,
    rejected: 0,
    camera: '',
    cam_tries: 0,
    photo_id: 0,
    ...over,
  }
}

export function status(over: Partial<StationStatus> = {}): StationStatus {
  return {
    uptime_s: 600,
    ssid: 'WAMIDH-STATION',
    incident: { active: false },
    nodes: [node()],
    journal: [{ age_s: 5, level: 0, text: 'Station prete' }],
    ...over,
  }
}

const ok = (body: unknown) => ({ ok: true, status: 200, json: () => Promise.resolve(body) })

/** Installs a fake fetch; `state.current` is what /api/status returns. */
export function fakeStation(initial: StationStatus, at = BASE) {
  const state = { current: initial }
  const fetch = vi.fn((url: string, init?: RequestInit) => {
    if (!url.startsWith(at)) return Promise.reject(new Error('unreachable'))
    const path = url.slice(at.length)
    if (path === '/api/status') return Promise.resolve(ok(state.current))
    if (path.startsWith('/api/photo'))
      return Promise.resolve(ok({ node_id: 1, photo_id: 1, jpeg_b64: '/9j/AAAA' }))
    if (path === '/api/ack' && init?.method === 'POST') {
      state.current = {
        ...state.current,
        incident: { ...state.current.incident, acked: true, ack_after_s: 12 },
      }
      return Promise.resolve(ok(state.current))
    }
    if (path === '/api/close' && init?.method === 'POST') {
      state.current = { ...state.current, incident: { active: false } }
      return Promise.resolve(ok(state.current))
    }
    return Promise.resolve({ ok: false, status: 404, json: () => Promise.resolve({}) })
  })
  vi.stubGlobal('fetch', fetch)
  return { state, fetch }
}
