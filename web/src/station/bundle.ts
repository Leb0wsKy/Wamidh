// The data precomputed by the laptop's backend for the Android app (web/app-data/, written by
// `python -m wamidh_backend.export_app`). Bundled into the app's own code chunk: the browser
// dashboard never loads it.
import type { AppBundle } from './localApi'
import alertProposal from '../../app-data/alert_proposal.json'
import crews from '../../app-data/crews.json'
import forecasts from '../../app-data/forecasts.json'
import gateways from '../../app-data/gateways.json'
import meta from '../../app-data/meta.json'
import nodes from '../../app-data/nodes.json'
import risk from '../../app-data/risk.json'
import routes from '../../app-data/routes.json'
import stations from '../../app-data/stations.json'
import towers from '../../app-data/towers.json'
import zones from '../../app-data/zones.json'

// JSON imports are typed loosely by TypeScript; the shapes are the backend API's (api/types.ts).
export const BUNDLE = {
  meta,
  nodes,
  gateways,
  risk,
  stations,
  crews,
  zones,
  towers,
  routes,
  alertProposal,
  forecasts,
} as unknown as AppBundle
