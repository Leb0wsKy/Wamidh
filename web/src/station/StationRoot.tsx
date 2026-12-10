import { useCallback, useEffect, useMemo, useState } from 'react'
import { ApiProvider } from '../api/ApiProvider'
import App from '../App'
import { BUNDLE } from './bundle'
import { StationLocalApi } from './localApi'
import { saveStation, savedStation } from './platform'
import { StationSetup } from './StationSetup'

/** The full dashboard, fed by the station ESP32 through the in-app backend (localApi.ts). */
function StationApp({ base }: { base: string }) {
  const api = useMemo(() => new StationLocalApi(base, BUNDLE), [base])
  useEffect(() => api.start(), [api])
  return (
    <ApiProvider api={api}>
      <App />
    </ApiProvider>
  )
}

/**
 * The Android app: find the station on the phone's WiFi (once; the address is remembered),
 * then the same dashboard as on the laptop.
 */
export function StationRoot() {
  const [base, setBase] = useState<string | null>(savedStation)
  const onFound = useCallback((b: string) => {
    saveStation(b)
    setBase(b)
  }, [])
  if (!base) return <StationSetup onFound={onFound} />
  return <StationApp base={base} />
}
