import { Capacitor } from '@capacitor/core'

/** True inside the Android app (Capacitor), false in a browser. */
export const isApp = (): boolean => Capacitor.isNativePlatform()

const KEY = 'wamidh.station'

/** The station ESP32 the app last used ("http://192.168.4.1"), or null. */
export function savedStation(): string | null {
  try {
    return localStorage.getItem(KEY)
  } catch {
    return null
  }
}

export function saveStation(base: string): void {
  try {
    localStorage.setItem(KEY, base)
  } catch {
    // not remembered: the app searches again next time
  }
}

/** Back to the station search (header button in the app). */
export function changeStation(): void {
  try {
    localStorage.removeItem(KEY)
  } catch {
    // nothing saved
  }
  location.reload()
}
