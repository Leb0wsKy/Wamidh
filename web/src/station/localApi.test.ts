import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import type { Forecast, LiveEvent, NavRoute, SensorNode } from '../api/types'
import { BASE, fakeStation, node, status } from './fakeStation'
import { StationLocalApi, calmReading, type AppBundle } from './localApi'

const T0 = Date.parse('2026-12-08T10:00:00Z')

function sensor(id: number): SensorNode {
  return {
    id,
    lon: 8.6 + id / 100,
    lat: 36.7,
    state: 'OFFLINE',
    last_seen: null,
    battery_v: null,
    risk_percentile: 90,
    gateway_id: 35,
    access_point: { lon: 8.62, lat: 36.71, road_type: 'residential' },
  }
}

function forecastAt(minutes: number): Forecast {
  return {
    incident_id: 1,
    computed_at: '2026-01-01T00:01:00Z',
    fire_minutes: minutes,
    ignition: { lon: 8.6, lat: 36.7, uncertainty_m: 60, at: '2026-01-01T00:00:00Z' },
    observed: [{ node_id: 1, event: 'FIRE', at: '2026-01-01T00:00:00Z' }],
  } as unknown as Forecast
}

const BUNDLE: AppBundle = {
  meta: {
    node_id: 1,
    t0: '2026-01-01T00:00:00Z',
    time_scale: 60,
    silent_after_s: { NORMAL: 40, ALERT: 20, FIRE: 10 },
    coverage_radius_m: 500,
  },
  nodes: [sensor(1), sensor(2), sensor(3)],
  gateways: [],
  risk: {
    url: '/placement/risk.png',
    bounds: [
      [36, 8],
      [37, 9],
    ],
  },
  stations: [{ id: 1, name: 'Aïn Draham', lon: 8.69, lat: 36.79 }],
  crews: [{ id: 1, name: 'Équipe 1', station_id: 1 }],
  zones: { type: 'FeatureCollection', features: [] },
  towers: { type: 'FeatureCollection', features: [] },
  routes: { '1': { incident_id: 1, origin: { source: 'station' } } as unknown as NavRoute },
  alertProposal: {
    incident_id: 1,
    radius_km: 3,
    zones: [{ id: 7, label: 'Douar' } as never],
    people: 900,
    tower_ids: [],
    headline: 'H',
    description: 'D',
    instruction: 'I',
  },
  forecasts: [
    { offset_s: 0, forecast: forecastAt(0) },
    { offset_s: 30, forecast: forecastAt(30) },
    { offset_s: 60, forecast: forecastAt(60) },
  ],
}

const fireStatus = () =>
  status({
    incident: { active: true, id: 1, first_node: 1, since_s: 1, acked: false },
    nodes: [node({ state: 'FIRE', temp_c: 55, flame: true, fire_prob: 0.95 })],
  })

let clock = T0
const make = () => new StationLocalApi(BASE, BUNDLE, () => clock)

beforeEach(() => {
  clock = T0
  localStorage.clear()
})
afterEach(() => vi.unstubAllGlobals())

describe('StationLocalApi (Android app backend)', () => {
  it('shows the real sensor from the station and the others as healthy stand-ins', async () => {
    fakeStation(status())
    const api = make()
    expect((await api.listNodes()).find((n) => n.id === 1)?.state).toBe('OFFLINE')
    await api.refresh()
    const nodes = await api.listNodes()
    expect(nodes.find((n) => n.id === 1)).toMatchObject({
      state: 'NORMAL',
      readings: { temp_c: 24.5 },
    })
    expect(nodes.filter((n) => n.id !== 1).every((n) => n.state === 'NORMAL')).toBe(true)
    expect(calmReading(2, T0).fire_prob).toBeLessThan(0.1)
  })

  it('opens an incident on FIRE, as the backend does, and announces it', async () => {
    fakeStation(fireStatus())
    const api = make()
    const events: LiveEvent[] = []
    api.subscribe((e) => events.push(e))
    await api.refresh()
    const [inc] = await api.listIncidents()
    expect(inc).toMatchObject({ id: 1, status: 'STATION_NOTIFIED', first_node_id: 1 })
    expect(inc!.events.map((e) => e.type)).toEqual(['node_fire', 'station_notified'])
    expect(events.some((e) => e.kind === 'incident')).toBe(true)
  })

  it('runs the lifecycle, and tells the station on acknowledge and close', async () => {
    const { fetch } = fakeStation(fireStatus())
    const api = make()
    await api.refresh()
    await expect(api.assign(1, 1)).rejects.toThrow('must acknowledge')
    await api.acknowledge(1)
    expect(fetch).toHaveBeenCalledWith(
      `${BASE}/api/ack`,
      expect.objectContaining({ method: 'POST' }),
    )
    await api.assign(1, 1)
    await expect(api.setStatus(1, 'ON_SITE', 1)).rejects.toThrow('not allowed')
    for (const s of ['EN_ROUTE', 'ON_SITE', 'UNDER_CONTROL', 'CLOSED'] as const)
      await api.setStatus(1, s, 1)
    expect(fetch).toHaveBeenCalledWith(
      `${BASE}/api/close`,
      expect.objectContaining({ method: 'POST' }),
    )
    const [inc] = await api.listIncidents()
    expect(inc!.events.map((e) => e.type)).toEqual([
      'node_fire',
      'station_notified',
      'acknowledged',
      'crew_assigned',
      'status',
      'status',
      'status',
      'status',
    ])
  })

  it('follows an acknowledgement made on the station itself', async () => {
    const { state } = fakeStation(fireStatus())
    const api = make()
    await api.refresh()
    state.current = { ...state.current, incident: { ...state.current.incident, acked: true } }
    await api.refresh()
    expect((await api.listIncidents())[0]!.status).toBe('ACKNOWLEDGED')
  })

  it('does not open the same fire twice after the app restarts', async () => {
    fakeStation(fireStatus())
    await make().refresh()
    const again = make()
    await again.refresh()
    expect(await again.listIncidents()).toHaveLength(1)
  })

  it('logs the camera verdict once and carries the photo', async () => {
    fakeStation(
      status({
        incident: { active: true, id: 1, first_node: 1, acked: false },
        nodes: [node({ state: 'FIRE', camera: 'fire', cam_prob: 0.9, cam_tries: 1, photo_id: 1 })],
      }),
    )
    const api = make()
    await api.refresh()
    await api.refresh()
    const n = (await api.listNodes()).find((x) => x.id === 1)!
    expect(n.camera).toMatchObject({ verdict: 'fire', has_photo: true })
    expect(n.camera?.photo_url).toBe('data:image/jpeg;base64,/9j/AAAA')
    const types = (await api.listIncidents())[0]!.events.map((e) => e.type)
    expect(types.filter((t) => t === 'camera')).toHaveLength(1)
  })

  it('replays the precomputed forecast for the fire time, on the live timestamps', async () => {
    fakeStation(fireStatus())
    const api = make()
    await api.refresh()
    clock = T0 + 40_000 // 40 s later: the +30 s snapshot
    const f = await api.forecast(1)
    expect(f.fire_minutes).toBe(30)
    expect(f.ignition.at).toBe('2026-12-08T10:00:00Z')
    expect(f.observed[0]!.at).toBe('2026-12-08T10:00:00Z')
  })

  it('alerts residents only after the acknowledgement', async () => {
    fakeStation(fireStatus())
    const api = make()
    await api.refresh()
    await expect(api.sendAlert(1, 'dispatcher')).rejects.toThrow('acknowledge')
    await api.acknowledge(1)
    const sent = await api.sendAlert(1, 'dispatcher')
    const [alert] = await api.listAlerts(true)
    expect(alert).toMatchObject({ id: sent.id, people: 900, status: 'Exercise', active: true })
    expect(alert!.message_ar).toBe('H\nD\nI')
  })
})

describe('resident alert by SMS (Android app)', () => {
  const smsTypes = async (api: StationLocalApi) =>
    (await api.listIncidents())[0]!.events
      .filter((e) => e.type === 'sms')
      .map((e) => `${String(e.payload.to)} ${String(e.payload.status)}`)

  it('texts the alert to the configured phones and logs sent and delivered', async () => {
    fakeStation(fireStatus())
    const send = vi.fn().mockResolvedValue({
      messages: [
        { key: 'a', to: '+21611111147' },
        { key: 'b', to: '+21622222258' },
      ],
    })
    const sms = { recipients: () => ['+21611111147', '+21622222258'], send, onStatus: () => {} }
    const api = new StationLocalApi(BASE, BUNDLE, () => clock, sms)
    await api.refresh()
    await api.acknowledge(1)
    await api.sendAlert(1, 'dispatcher')
    await vi.waitFor(() =>
      expect(send).toHaveBeenCalledWith(['+21611111147', '+21622222258'], 'H\nD\nI'),
    )
    await Promise.resolve()

    api.onSms({ key: 'a', to: '+21611111147', status: 'sent' })
    api.onSms({ key: 'a', to: '+21611111147', status: 'delivered' })
    api.onSms({ key: 'b', to: '+21622222258', status: 'failed', error: 'code 4' })
    expect(await smsTypes(api)).toEqual([
      '•••• 47 sending',
      '•••• 58 sending',
      '•••• 47 sent',
      '•••• 47 delivered',
      '•••• 58 failed',
    ])
  })

  it('logs a failure when the phone cannot send (permission refused)', async () => {
    fakeStation(fireStatus())
    const sms = {
      recipients: () => ['+21611111147'],
      send: vi.fn().mockRejectedValue(new Error('SMS permission refused')),
      onStatus: () => {},
    }
    const api = new StationLocalApi(BASE, BUNDLE, () => clock, sms)
    await api.refresh()
    await api.acknowledge(1)
    await api.sendAlert(1, 'dispatcher')
    await vi.waitFor(async () =>
      expect(await smsTypes(api)).toEqual(['•••• 47 sending', '•••• 47 failed']),
    )
  })

  it('sends nothing without configured numbers', async () => {
    fakeStation(fireStatus())
    const send = vi.fn()
    const api = new StationLocalApi(BASE, BUNDLE, () => clock, {
      recipients: () => [],
      send,
      onStatus: () => {},
    })
    await api.refresh()
    await api.acknowledge(1)
    await api.sendAlert(1, 'dispatcher')
    expect(send).not.toHaveBeenCalled()
    expect(await smsTypes(api)).toEqual([])
  })
})
