// The Android app: the web app (dist/) inside a native shell, made with Capacitor. Inside the app
// the dashboard is fed by the station ESP32 directly (src/station), without the laptop. Station
// requests use the WiFi and map tiles use mobile data (android/.../NetworkRoutesPlugin.java).
// Build: scripts\build-apk.ps1 from the repo root.
import type { CapacitorConfig } from '@capacitor/cli'

const config: CapacitorConfig = {
  appId: 'tn.wamidh.app',
  appName: 'Wamidh',
  webDir: 'dist',
  server: {
    // The station ESP32 speaks plain HTTP on the local WiFi (no certificate on a microcontroller).
    androidScheme: 'http',
    cleartext: true,
  },
}

export default config
