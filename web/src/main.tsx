import 'leaflet/dist/leaflet.css'
import { StrictMode, Suspense } from 'react'
import { createRoot } from 'react-dom/client'
import { ApiProvider } from './api/ApiProvider'
import App from './App'
import './i18n'
import './index.css'
import { LazyStationRoot } from './station/lazy'
import { isApp } from './station/platform'
import { registerSW } from 'virtual:pwa-register'

if (isApp()) {
  // Remove the service worker an earlier version of the app may have installed: it would keep
  // serving that version's pages instead of the ones inside the new APK.
  void navigator.serviceWorker?.getRegistrations().then(async (regs) => {
    if (regs.length === 0) return
    await Promise.all(regs.map((r) => r.unregister()))
    location.reload()
  })
} else {
  // Browser: offline-capable dashboard (PWA), updated automatically.
  registerSW({ immediate: true })
}

createRoot(document.getElementById('root')!).render(
  <StrictMode>
    {/* Same dashboard everywhere. In the Android app it is fed by the station ESP32 through
        an in-app backend (src/station); in the browser, by the laptop's backend. */}
    {isApp() ? (
      <Suspense fallback={null}>
        <LazyStationRoot />
      </Suspense>
    ) : (
      <ApiProvider>
        <App />
      </ApiProvider>
    )}
  </StrictMode>,
)
