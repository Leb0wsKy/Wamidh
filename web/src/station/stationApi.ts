// Client for the station ESP32 (firmware/wamidh_station), used by the Android app on its own,
// without the laptop: GET /api/status, GET /api/photo?node=ID, POST /api/ack, POST /api/close.
// In the app these requests go through NetworkRoutes (android/.../NetworkRoutesPlugin.java): native
// HTTP on the WiFi network, while the rest of the app (map tiles) uses mobile data. Native
// requests also need no CORS headers, which the ESP32's web server does not send.

import { Capacitor, registerPlugin } from '@capacitor/core'
import type { NodeCamera, NodeState } from '../api/types'

interface NetworkRoutes {
  request(opts: {
    url: string
    method: 'GET' | 'POST'
    timeoutMs: number
  }): Promise<{ status: number; body: string }>
}
const NetworkRoutes = registerPlugin<NetworkRoutes>('NetworkRoutes')

export interface StationNode {
  id: number
  state: NodeState
  /** seconds since the station last heard this node */
  age_s: number
  gas_ratio: number
  temp_c: number
  rh_pct: number
  flame: boolean
  fire_prob: number
  battery_v: number
  rssi: number
  received: number
  lost: number
  rejected: number
  /** "" while the camera has not been consulted */
  camera: '' | NodeCamera['verdict']
  cam_prob?: number
  cam_tries: number
  /** +1 on every new photo; 0 = none yet */
  photo_id: number
  photo_age_s?: number
}

export interface StationIncident {
  active: boolean
  id?: number
  first_node?: number
  nodes?: number
  since_s?: number
  acked?: boolean
  ack_after_s?: number
}

export interface StationLogLine {
  age_s: number
  /** 0 info, 1 warning, 2 fire */
  level: number
  text: string
}

export interface StationStatus {
  uptime_s: number
  ssid: string
  incident: StationIncident
  nodes: StationNode[]
  journal: StationLogLine[]
}

/** "http://host" without a trailing slash; a bare address gets http://. "" if empty. */
export function normaliseStation(input: string): string {
  let s = input.trim().replace(/\/+$/, '')
  if (!s) return ''
  if (!/^https?:\/\//i.test(s)) s = `http://${s}`
  return s
}

function isStatus(x: unknown): x is StationStatus {
  const o = x as Partial<StationStatus> | null
  return !!o && typeof o === 'object' && Array.isArray(o.nodes) && !!o.incident
}

/** Resolve within `ms` or fail: native HTTP requests cannot always be aborted. */
function withTimeout<T>(p: Promise<T>, ms: number): Promise<T> {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error('timeout')), ms)
    p.then(
      (v) => {
        clearTimeout(timer)
        resolve(v)
      },
      (e: unknown) => {
        clearTimeout(timer)
        reject(e instanceof Error ? e : new Error(String(e)))
      },
    )
  })
}

async function json(base: string, path: string, init: RequestInit, ms: number): Promise<unknown> {
  const url = `${base}${path}`
  if (Capacitor.isNativePlatform()) {
    // Android app: on the station's WiFi, whichever network carries the rest of the app.
    const method = init.method === 'POST' ? 'POST' : 'GET'
    const res = await withTimeout(NetworkRoutes.request({ url, method, timeoutMs: ms }), ms + 500)
    if (res.status < 200 || res.status >= 300) throw new Error(`HTTP ${res.status}`)
    return JSON.parse(res.body) as unknown
  }
  const res = await withTimeout(fetch(url, { cache: 'no-store', ...init }), ms)
  if (!res.ok) throw new Error(`HTTP ${res.status}`)
  return res.json()
}

export async function getStatus(base: string, ms: number): Promise<StationStatus> {
  const data = await json(base, '/api/status', {}, ms)
  if (!isStatus(data)) throw new Error('not a Wamidh station')
  return data
}

/** Acknowledge the open incident (stops the station's siren); returns the new status. */
export async function acknowledge(base: string, ms: number): Promise<StationStatus> {
  const data = await json(base, '/api/ack', { method: 'POST' }, ms)
  if (!isStatus(data)) throw new Error('not a Wamidh station')
  return data
}

/** Close the incident; returns the new status. */
export async function closeIncident(base: string, ms: number): Promise<StationStatus> {
  const data = await json(base, '/api/close', { method: 'POST' }, ms)
  if (!isStatus(data)) throw new Error('not a Wamidh station')
  return data
}

/** The node's latest photo as a data: URL, ready for an <img>. */
export async function getPhoto(base: string, nodeId: number, ms: number): Promise<string> {
  const data = (await json(base, `/api/photo?node=${nodeId}`, {}, ms)) as { jpeg_b64?: string }
  if (!data.jpeg_b64) throw new Error('no photo')
  return `data:image/jpeg;base64,${data.jpeg_b64}`
}

/**
 * Find the station among candidate addresses, all tried at once. Resolves to the first one
 * that answers like a Wamidh station, or null.
 */
export async function findStation(candidates: string[], ms: number): Promise<string | null> {
  if (candidates.length === 0) return null
  try {
    return await Promise.any(candidates.map((base) => getStatus(base, ms).then(() => base)))
  } catch {
    return null
  }
}
