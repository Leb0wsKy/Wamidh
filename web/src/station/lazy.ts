import { lazy } from 'react'

/** The Android app's root, loaded only inside the app (its code and bundled data). */
export const LazyStationRoot = lazy(() =>
  import('./StationRoot').then((m) => ({ default: m.StationRoot })),
)
