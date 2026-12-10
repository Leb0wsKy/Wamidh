// The Android app's backend, inside the app: the full dashboard without the laptop.
//
// - The real sensor (node 1) is the node the station ESP32 reports (polled over the station's
//   WiFi). The other 199 placement sites are shown as healthy sensors: NORMAL, plausible
//   readings, checking in regularly. They are display-only stand-ins, like the laptop's
//   simulated sensors on a quiet day.
// - Incidents follow the backend's rules (backend/src/wamidh_backend/core.py, ported below):
//   a FIRE at the real sensor opens one, the station is notified, acknowledge, crew, statuses,
//   audit log. Acknowledge and close are also sent to the station (siren off, incident closed).
// - Routes, the spread forecast and the resident alert need the backend's Python engines: they
//   were computed by the real backend for a fire at the real sensor and bundled
//   (python -m wamidh_backend.export_app, web/app-data/). They are replayed with the live
//   fire's timestamps.

import type {
  AlertProposal,
  AlertZone,
  CellTower,
  Crew,
  EmberApi,
  FeatureCollection,
  Forecast,
  Gateway,
  History,
  HistoryPoint,
  Incident,
  IncidentEvent,
  IncidentStatus,
  LiveEvent,
  LonLat,
  NavRoute,
  NodeState,
  PublicAlert,
  RiskOverlay,
  SensorNode,
  Station,
} from '../api/types'
import { STATION_APP } from '../config'
import {
  acknowledge as stationAck,
  closeIncident as stationClose,
  getPhoto,
  getStatus,
  type StationNode,
  type StationStatus,
} from './stationApi'
import { maskNumber, onSmsStatus, sendSms, smsRecipients, type SmsStatus } from './sms'

/** Real SMS on the resident alert (sms.ts); injectable for tests. */
export interface SmsPort {
  recipients(): string[]
  send(to: string[], text: string): Promise<{ messages: { key: string; to: string }[] }>
  onStatus(fn: (s: SmsStatus) => void): void
}

const PHONE_SMS: SmsPort = {
  recipients: smsRecipients,
  send: sendSms,
  onStatus: (fn) => void onSmsStatus(fn),
}

/** What `python -m wamidh_backend.export_app` writes to web/app-data/. */
export interface AppBundle {
  meta: {
    node_id: number
    t0: string
    time_scale: number
    silent_after_s: Partial<Record<NodeState, number>>
    coverage_radius_m: number
  }
  nodes: SensorNode[]
  gateways: Gateway[]
  risk: RiskOverlay
  stations: Station[]
  crews: Crew[]
  zones: FeatureCollection<AlertZone>
  towers: FeatureCollection<CellTower>
  routes: Record<string, NavRoute>
  alertProposal: AlertProposal
  forecasts: { offset_s: number; forecast: Forecast }[]
}

// --- incident rules, as in core.py ---------------------------------------------------------
const CREW_NEXT: Partial<Record<IncidentStatus, IncidentStatus[]>> = {
  ACKNOWLEDGED: ['EN_ROUTE', 'FALSE_ALARM'],
  EN_ROUTE: ['ON_SITE', 'FALSE_ALARM'],
  ON_SITE: ['UNDER_CONTROL', 'FALSE_ALARM'],
  UNDER_CONTROL: ['CLOSED'],
}
const CLOSED: IncidentStatus[] = ['CLOSED', 'FALSE_ALARM']
const isClosed = (s: IncidentStatus) => CLOSED.includes(s)

const STORE_KEY = 'wamidh.app.v1'
/** Readings kept for the real sensor's trend (one every 20 s: 2 h). */
const HISTORY_EVERY_MS = 20_000
const HISTORY_MAX = 360

const iso = (ms: number) => new Date(Math.floor(ms / 1000) * 1000).toISOString().replace('.000', '')

/** Small deterministic noise in [-1, 1] for a node and a time step. */
function wobble(id: number, step: number): number {
  const x = Math.sin(id * 12.9898 + step * 78.233) * 43758.5453
  return (x - Math.floor(x)) * 2 - 1
}

/**
 * Display-only readings of a healthy stand-in sensor at time `ms`: a daily temperature cycle,
 * humid nights, clean air, a low on-board fire estimate. ASSUMPTION: typical Kroumirie values,
 * not measurements.
 */
export function calmReading(id: number, ms: number) {
  const hour = (ms / 3_600_000 + 1) % 24 // Africa/Tunis is UTC+1
  const day = Math.sin(((hour - 9) / 24) * 2 * Math.PI) // warmest mid-afternoon
  const step = Math.floor(ms / 30_000)
  const spot = wobble(id, 0)
  return {
    temp_c: Math.round((19 + 5 * day + 1.5 * spot + 0.3 * wobble(id, step)) * 10) / 10,
    rh_pct: Math.round(62 - 15 * day + 4 * spot + 1.5 * wobble(id, step + 7)),
    gas_ratio: Math.round((1 + 0.02 * wobble(id, step + 3)) * 100) / 100,
    flame: false,
    fire_prob: Math.round((0.03 + 0.015 * wobble(id, step + 5)) * 100) / 100,
    battery_v: Math.round((3.95 + 0.12 * spot) * 100) / 100,
  }
}

interface Saved {
  incidents: Incident[]
  alerts: (PublicAlert & { confirmed_by: string })[]
  nextIncident: number
  nextAlert: number
}

export class StationLocalApi implements EmberApi {
  private readonly listeners = new Set<(e: LiveEvent) => void>()
  private readonly connListeners = new Set<(up: boolean) => void>()
  private readonly nodes = new Map<number, SensorNode>()
  private readonly realId: number
  private incidents: Incident[] = []
  private alerts: Saved['alerts'] = []
  private nextIncident = 1
  private nextAlert = 1
  private realHistory: HistoryPoint[] = []
  private lastPhoto = { id: 0, url: '' }
  private lastForecastStep = new Map<number, number>()
  private failures = 0
  private up = false
  private timer: ReturnType<typeof setInterval> | null = null
  private polling = false
  private rotation = 0

  private readonly station: string
  private readonly bundle: AppBundle
  private readonly now: () => number
  private readonly sms: SmsPort
  /** SMS in flight -> the incident whose log gets its status */
  private readonly smsIncident = new Map<string, number>()

  constructor(
    station: string,
    bundle: AppBundle,
    now: () => number = Date.now,
    sms: SmsPort = PHONE_SMS,
  ) {
    this.station = station
    this.bundle = bundle
    this.now = now
    this.sms = sms
    this.realId = bundle.meta.node_id
    const t = this.now()
    for (const n of bundle.nodes) {
      const base = { ...n, coverage_radius_m: n.coverage_radius_m ?? bundle.meta.coverage_radius_m }
      this.nodes.set(
        n.id,
        n.id === this.realId ? { ...base, state: 'OFFLINE' } : this.calm(base, t),
      )
    }
    this.load()
  }

  // --- lifecycle -----------------------------------------------------------------------------

  /** One poll of the station now (tests; the app polls with `start`). */
  refresh(): Promise<void> {
    return this.poll()
  }

  /** Start polling the station; returns a stop function. */
  start(): () => void {
    if (this.sms.recipients().length > 0) this.sms.onStatus((st) => this.onSms(st))
    void this.poll()
    this.timer = setInterval(() => void this.poll(), STATION_APP.pollMs)
    return () => {
      if (this.timer) clearInterval(this.timer)
      this.timer = null
    }
  }

  private emit(e: LiveEvent) {
    for (const l of this.listeners) l(e)
  }

  private setUp(up: boolean) {
    if (up === this.up) return
    this.up = up
    for (const l of this.connListeners) l(up)
  }

  private load() {
    try {
      const raw = localStorage.getItem(STORE_KEY)
      if (!raw) return
      const s = JSON.parse(raw) as Saved
      this.incidents = s.incidents
      this.alerts = s.alerts
      this.nextIncident = s.nextIncident
      this.nextAlert = s.nextAlert
    } catch {
      // a corrupt store starts empty
    }
  }

  private save() {
    const s: Saved = {
      incidents: this.incidents,
      alerts: this.alerts,
      nextIncident: this.nextIncident,
      nextAlert: this.nextAlert,
    }
    try {
      localStorage.setItem(STORE_KEY, JSON.stringify(s))
    } catch {
      // storage full or blocked: incidents live until the app closes
    }
  }

  // --- the stand-in sensors ----------------------------------------------------------------

  private calm(n: SensorNode, t: number): SensorNode {
    const r = calmReading(n.id, t)
    // Check-in times spread over the reporting window, as real sensors would.
    const lag = (n.id * 7919) % 25_000
    const received = Math.floor((t - lag) / 30_000) % 100_000
    return {
      ...n,
      state: 'NORMAL',
      last_seen: iso(t - lag),
      battery_v: r.battery_v,
      readings: {
        temp_c: r.temp_c,
        rh_pct: r.rh_pct,
        gas_ratio: r.gas_ratio,
        flame: r.flame,
        fire_prob: r.fire_prob,
      },
      link: { received, lost: 0, rejected: 0 },
    }
  }

  /** A few stand-in sensors check in at every poll, so each one is heard every ~30 s. */
  private heartbeat(t: number) {
    const others = [...this.nodes.values()].filter((n) => n.id !== this.realId)
    const per = Math.max(1, Math.ceil(others.length / (30_000 / STATION_APP.pollMs)))
    for (let k = 0; k < per; k++) {
      const n = others[(this.rotation + k) % others.length]
      if (!n) continue
      const next = this.calm(n, t)
      this.nodes.set(n.id, next)
      this.emit({ kind: 'node', node: next })
    }
    this.rotation = (this.rotation + per) % Math.max(1, others.length)
  }

  // --- the real sensor, from the station ----------------------------------------------------

  private async poll() {
    if (this.polling) return
    this.polling = true
    const t = this.now()
    try {
      const st = await getStatus(this.station, STATION_APP.requestTimeoutMs)
      this.failures = 0
      this.setUp(true)
      await this.applyStation(st, this.now())
    } catch {
      this.failures += 1
      if (this.failures >= STATION_APP.lostAfterFailures) this.setUp(false)
    } finally {
      this.heartbeat(t)
      this.tickForecasts(t)
      this.polling = false
    }
  }

  /** The station node wired to the real sensor: same id, else the first one it knows. */
  private pick(st: StationStatus): StationNode | undefined {
    return st.nodes.find((n) => n.id === this.realId) ?? st.nodes[0]
  }

  private async applyStation(st: StationStatus, t: number) {
    const s = this.pick(st)
    const prev = this.nodes.get(this.realId)
    if (!prev) return
    if (s) {
      if (s.photo_id > 0 && s.photo_id !== this.lastPhoto.id) {
        try {
          this.lastPhoto = {
            id: s.photo_id,
            url: await getPhoto(this.station, s.id, STATION_APP.requestTimeoutMs),
          }
        } catch {
          // fetched again at the next poll
        }
      }
      const was = prev.state
      const node: SensorNode = {
        ...prev,
        state: s.state,
        last_seen: iso(t - s.age_s * 1000),
        battery_v: s.battery_v,
        readings: {
          temp_c: s.temp_c,
          rh_pct: s.rh_pct,
          gas_ratio: s.gas_ratio,
          flame: s.flame,
          fire_prob: s.fire_prob,
        },
        link: { received: s.received, lost: s.lost, rejected: s.rejected },
        last_alert_at: s.state === 'ALERT' ? iso(t) : (prev.last_alert_at ?? null),
        last_fire_at: s.state === 'FIRE' ? iso(t) : (prev.last_fire_at ?? null),
        camera: s.camera
          ? {
              verdict: s.camera,
              ts: iso(t - (s.photo_age_s ?? 0) * 1000),
              cam_prob: s.cam_prob ?? null,
              cam_tries: s.cam_tries,
              has_photo: this.lastPhoto.id > 0 && this.lastPhoto.id === s.photo_id,
              photo_url: this.lastPhoto.id === s.photo_id ? this.lastPhoto.url : undefined,
            }
          : (prev.camera ?? null),
      }
      this.nodes.set(this.realId, node)
      this.emit({ kind: 'node', node })
      this.record(node, t)

      if (node.state === 'FIRE' && was !== 'FIRE') this.onFire(node, t)
      if (node.state === 'LOST_PROBABLY_BURNED' && was !== 'LOST_PROBABLY_BURNED')
        this.onLost(node, t)
      if (node.camera) this.onCamera(node, t)
    }
    // Acknowledged on the station itself (its button or its web page): the station knows.
    if (st.incident.active && st.incident.acked) {
      for (const inc of this.incidents)
        if (inc.status === 'STATION_NOTIFIED' || inc.status === 'NEW') this.ack(inc, t)
    }
  }

  private record(n: SensorNode, t: number) {
    const last = this.realHistory.at(-1)
    if (last && t - Date.parse(last.ts) < HISTORY_EVERY_MS && last.state === n.state) return
    const r = n.readings ?? {}
    this.realHistory.push({
      ts: iso(t),
      state: n.state,
      temp_c: r.temp_c ?? 0,
      rh_pct: r.rh_pct ?? 0,
      gas_ratio: r.gas_ratio ?? 1,
      fire_prob: r.fire_prob ?? 0,
      battery_v: n.battery_v ?? 0,
    })
    if (this.realHistory.length > HISTORY_MAX) this.realHistory.shift()
  }

  // --- incidents (core.py) -----------------------------------------------------------------

  private publish(inc: Incident) {
    this.save()
    this.emit({ kind: 'incident', incident: structuredClone(inc) })
  }

  private event(inc: Incident, t: number, type: string, payload: Record<string, unknown> = {}) {
    inc.events.push({ ts: iso(t), type, payload } as IncidentEvent)
  }

  private onFire(node: SensorNode, t: number) {
    // The app restarted during a fire (the phone app closes more often than the laptop's
    // backend): the station still says FIRE, the open incident is the same fire.
    if (this.incidents.some((i) => !isClosed(i.status) && i.node_ids.includes(node.id))) return
    const inc: Incident = {
      id: this.nextIncident++,
      status: 'NEW',
      first_node_id: node.id,
      estimated_origin: { lon: node.lon, lat: node.lat },
      created_at: iso(t),
      acknowledged_at: null,
      access_point: node.access_point ?? null,
      node_ids: [node.id],
      assigned_crew: null,
      events: [],
    }
    this.event(inc, t, 'node_fire', { node_id: node.id })
    // The station's own siren is already on: it opened its incident on the same FIRE.
    inc.status = 'STATION_NOTIFIED'
    this.event(inc, t, 'station_notified')
    this.incidents.push(inc)
    this.publish(inc)
  }

  private onLost(node: SensorNode, t: number) {
    for (const inc of this.incidents)
      if (!isClosed(inc.status) && inc.node_ids.includes(node.id)) {
        this.event(inc, t, 'node_lost', { node_id: node.id })
        this.publish(inc)
      }
  }

  private onCamera(node: SensorNode, t: number) {
    const cam = node.camera
    if (!cam) return
    const inc = [...this.incidents]
      .reverse()
      .find((i) => !isClosed(i.status) && i.node_ids.includes(node.id))
    if (!inc) return
    const logged = inc.events.some(
      (e) =>
        e.type === 'camera' &&
        (e.payload as { node_id?: number; verdict?: string }).node_id === node.id &&
        (e.payload as { verdict?: string }).verdict === cam.verdict,
    )
    if (logged) return
    const payload: Record<string, unknown> = { node_id: node.id, verdict: cam.verdict }
    if (cam.cam_prob != null) payload.cam_prob = cam.cam_prob
    this.event(inc, t, 'camera', payload)
    this.publish(inc)
  }

  private get(id: number): Incident {
    const inc = this.incidents.find((i) => i.id === id)
    if (!inc) throw new Error(`incident ${id} not found`)
    return inc
  }

  private ack(inc: Incident, t: number) {
    inc.status = 'ACKNOWLEDGED'
    inc.acknowledged_at = iso(t)
    this.event(inc, t, 'acknowledged')
    this.publish(inc)
  }

  async acknowledge(incidentId: number): Promise<Incident> {
    const inc = this.get(incidentId)
    if (inc.status !== 'NEW' && inc.status !== 'STATION_NOTIFIED')
      throw new Error(`incident ${incidentId} is already ${inc.status}`)
    // Siren off on the station; the dashboard acknowledges even if the station is out of reach.
    await stationAck(this.station, STATION_APP.requestTimeoutMs).catch(() => undefined)
    this.ack(inc, this.now())
    return structuredClone(inc)
  }

  async assign(incidentId: number, crewId: number): Promise<Incident> {
    const inc = this.get(incidentId)
    if (!this.bundle.crews.some((c) => c.id === crewId)) throw new Error(`crew ${crewId} not found`)
    if (isClosed(inc.status)) throw new Error(`incident ${incidentId} is ${inc.status}`)
    if (inc.status === 'NEW' || inc.status === 'STATION_NOTIFIED')
      throw new Error(`the station must acknowledge incident ${incidentId} first`)
    if (inc.assigned_crew !== null && inc.assigned_crew !== crewId)
      throw new Error(`incident ${incidentId} already taken by crew ${inc.assigned_crew}`)
    if (inc.assigned_crew !== crewId) {
      inc.assigned_crew = crewId
      this.event(inc, this.now(), 'crew_assigned', { crew_id: crewId })
      this.publish(inc)
    }
    return structuredClone(inc)
  }

  async setStatus(incidentId: number, status: IncidentStatus, crewId: number): Promise<Incident> {
    const inc = this.get(incidentId)
    if (inc.assigned_crew === null) throw new Error(`a crew must take incident ${incidentId} first`)
    if (crewId !== inc.assigned_crew)
      throw new Error(`incident ${incidentId} is handled by crew ${inc.assigned_crew}`)
    if (!(CREW_NEXT[inc.status] ?? []).includes(status))
      throw new Error(`transition ${inc.status} -> ${status} not allowed`)
    inc.status = status
    this.event(inc, this.now(), 'status', { status })
    this.publish(inc)
    if (isClosed(status))
      await stationClose(this.station, STATION_APP.requestTimeoutMs).catch(() => undefined)
    return structuredClone(inc)
  }

  // --- reads ---------------------------------------------------------------------------------

  async listNodes(): Promise<SensorNode[]> {
    return [...this.nodes.values()].map((n) => structuredClone(n))
  }
  async listGateways(): Promise<Gateway[]> {
    return this.bundle.gateways
  }
  async listIncidents(): Promise<Incident[]> {
    return structuredClone(this.incidents)
  }
  async riskOverlay(): Promise<RiskOverlay> {
    return this.bundle.risk
  }
  async listStations(): Promise<Station[]> {
    return this.bundle.stations
  }
  async listCrews(): Promise<Crew[]> {
    return this.bundle.crews
  }
  async listZones(): Promise<FeatureCollection<AlertZone>> {
    return this.bundle.zones
  }
  async listTowers(): Promise<FeatureCollection<CellTower>> {
    return this.bundle.towers
  }

  async history(minutes: number, nodeIds?: number[]): Promise<History> {
    const t = this.now()
    const since = t - minutes * 60_000
    const ids = nodeIds ?? [...this.nodes.keys()]
    const nodes = ids
      .filter((id) => this.nodes.has(id))
      .map((id) => {
        if (id === this.realId)
          return {
            node_id: id,
            points: this.realHistory.filter((p) => Date.parse(p.ts) >= since),
          }
        // A stand-in sensor: its readings every 30 s over the window.
        const points: HistoryPoint[] = []
        for (let s = Math.ceil(since / 30_000) * 30_000; s <= t; s += 30_000) {
          const r = calmReading(id, s)
          points.push({ ts: iso(s), state: 'NORMAL', ...r })
        }
        return { node_id: id, points: points.slice(-120) }
      })
    return {
      since: iso(since),
      now: iso(t),
      silent_after_s: this.bundle.meta.silent_after_s,
      nodes,
    }
  }

  // --- precomputed by the laptop's backend (web/app-data) ------------------------------------

  private forTheRealSensor(incidentId: number): Incident {
    const inc = this.get(incidentId)
    if (inc.first_node_id !== this.realId)
      throw new Error(`computed only for a fire at sensor ${this.realId}`)
    return inc
  }

  async route(incidentId: number, opts: { from?: LonLat; crewId?: number }): Promise<NavRoute> {
    this.forTheRealSensor(incidentId)
    // From the crew's station (a live-GPS route needs the laptop's road router).
    const r = this.bundle.routes[String(opts.crewId ?? '')] ?? Object.values(this.bundle.routes)[0]
    if (!r) throw new Error('no road route bundled')
    return { ...structuredClone(r), incident_id: incidentId }
  }

  /** Seconds of the fire, as the backend counts them (frozen once the incident is closed). */
  private fireSeconds(inc: Incident): number {
    const start = Date.parse(inc.created_at)
    const end = isClosed(inc.status)
      ? Math.max(...inc.events.map((e) => Date.parse(e.ts)))
      : this.now()
    return Math.max(0, (end - start) / 1000)
  }

  private snapshot(inc: Incident) {
    const s = this.fireSeconds(inc)
    const list = this.bundle.forecasts
    let i = 0
    for (let k = 0; k < list.length; k++) if (list[k]!.offset_s <= s) i = k
    return { index: i, snap: list[i]! }
  }

  async forecast(incidentId: number): Promise<Forecast> {
    const inc = this.forTheRealSensor(incidentId)
    const { snap } = this.snapshot(inc)
    const shift = Date.parse(inc.created_at) - Date.parse(this.bundle.meta.t0)
    const at = (v: string) => iso(Date.parse(v) + shift)
    const f = structuredClone(snap.forecast)
    return {
      ...f,
      incident_id: incidentId,
      computed_at: at(f.computed_at),
      closed: isClosed(inc.status),
      ignition: { ...f.ignition, at: at(f.ignition.at) },
      observed: f.observed.map((o) => ({ ...o, at: at(o.at) })),
    }
  }

  /** Tell the dashboards when an open fire moves on to its next precomputed forecast. */
  private tickForecasts(_t: number) {
    for (const inc of this.incidents) {
      if (isClosed(inc.status) || inc.first_node_id !== this.realId) continue
      const { index } = this.snapshot(inc)
      if (this.lastForecastStep.get(inc.id) === index) continue
      this.lastForecastStep.set(inc.id, index)
      this.emit({ kind: 'forecast', incident_id: inc.id, computed_at: iso(this.now()) })
    }
  }

  async alertProposal(incidentId: number): Promise<AlertProposal> {
    this.forTheRealSensor(incidentId)
    return { ...structuredClone(this.bundle.alertProposal), incident_id: incidentId }
  }

  async sendAlert(
    incidentId: number,
    confirmedBy: string,
  ): Promise<{ id: number; created_at: string }> {
    const inc = this.forTheRealSensor(incidentId)
    const p = this.bundle.alertProposal
    if (inc.status === 'NEW' || inc.status === 'STATION_NOTIFIED')
      throw new Error(`acknowledge incident ${incidentId} before alerting`)
    if (isClosed(inc.status)) throw new Error(`incident ${incidentId} is ${inc.status}`)
    if (p.zones.length === 0) throw new Error('no population zone near this incident')
    const t = this.now()
    const id = this.nextAlert++
    const message = `${p.headline}\n${p.description}\n${p.instruction}`
    // Delivery is simulated, as on the laptop (no cell broadcast operator connected).
    const alert = {
      id,
      incident_id: incidentId,
      created_at: iso(t),
      zones: p.zones.map((z) => ({ id: z.id, label: z.label })),
      people: p.people,
      headline: p.headline,
      message_ar: message,
      status: 'Exercise' as const,
      delivery: 'simulated',
      active: true,
      confirmed_by: confirmedBy.trim(),
    }
    this.alerts.push(alert)
    this.event(inc, t, 'public_alert', {
      alert_id: id,
      zone_ids: p.zones.map((z) => z.id),
      people: p.people,
      confirmed_by: alert.confirmed_by,
      delivery: alert.delivery,
    })
    this.publish(inc)
    // Also by real SMS to the configured phones; never delays or blocks the alert itself.
    void this.textAlert(inc, message)
    return { id, created_at: alert.created_at }
  }

  private async textAlert(inc: Incident, message: string) {
    const to = this.sms.recipients()
    if (to.length === 0) return
    for (const n of to) this.event(inc, this.now(), 'sms', { to: maskNumber(n), status: 'sending' })
    this.publish(inc)
    try {
      const { messages } = await this.sms.send(to, message)
      for (const m of messages) this.smsIncident.set(m.key, inc.id)
    } catch (e) {
      const error = e instanceof Error ? e.message : String(e)
      for (const n of to)
        this.event(inc, this.now(), 'sms', { to: maskNumber(n), status: 'failed', error })
      this.publish(inc)
    }
  }

  /** "sent" / "delivered" / "failed" reported by Android for one SMS. */
  onSms(st: SmsStatus) {
    const id = this.smsIncident.get(st.key)
    const inc = this.incidents.find((i) => i.id === id)
    if (!inc) return
    const payload: Record<string, unknown> = { to: maskNumber(st.to), status: st.status }
    if (st.error) payload.error = st.error
    this.event(inc, this.now(), 'sms', payload)
    this.publish(inc)
  }

  async listAlerts(activeOnly: boolean): Promise<PublicAlert[]> {
    return this.alerts
      .map(({ confirmed_by: _who, ...a }) => {
        const inc = this.incidents.find((i) => i.id === a.incident_id)
        return { ...a, active: !!inc && !isClosed(inc.status) }
      })
      .filter((a) => !activeOnly || a.active)
  }

  // --- live ----------------------------------------------------------------------------------

  subscribe(listener: (event: LiveEvent) => void): () => void {
    this.listeners.add(listener)
    return () => this.listeners.delete(listener)
  }

  onConnection(listener: (up: boolean) => void): () => void {
    this.connListeners.add(listener)
    listener(this.up)
    return () => this.connListeners.delete(listener)
  }
}
