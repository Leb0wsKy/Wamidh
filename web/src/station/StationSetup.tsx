import { useEffect, useState, type FormEvent } from 'react'
import { useTranslation } from 'react-i18next'
import { Icon } from '../components/Icon'
import { STATION_APP } from '../config'
import { directionOf } from '../i18n'
import { findStation, getStatus, normaliseStation } from './stationApi'

interface Props {
  /** address tried first (the last station used), if any */
  previous?: string | null
  onFound: (base: string) => void
  /** injectable for tests */
  candidates?: readonly string[]
}

/**
 * First screen of the Android app: find the station ESP32 on the phone's WiFi. Every known
 * address is tried at once; if none answers, the address can be typed (the station prints it on
 * its serial monitor).
 */
export function StationSetup({ previous, onFound, candidates = STATION_APP.candidates }: Props) {
  const { t, i18n } = useTranslation()
  const [searching, setSearching] = useState(true)
  const [address, setAddress] = useState(previous ?? '')
  const [checking, setChecking] = useState(false)
  const [error, setError] = useState<string | null>(null)

  // Each search is one attempt; "Search again" starts the next one.
  const [attempt, setAttempt] = useState(0)
  useEffect(() => {
    let cancelled = false
    const list = [...new Set([...(previous ? [previous] : []), ...candidates])]
    void findStation(list, STATION_APP.requestTimeoutMs).then((found) => {
      if (cancelled) return
      if (found) onFound(found)
      else setSearching(false)
    })
    return () => {
      cancelled = true
    }
  }, [attempt, previous, candidates, onFound])

  const searchAgain = () => {
    setSearching(true)
    setError(null)
    setAttempt((a) => a + 1)
  }

  const submit = async (e: FormEvent) => {
    e.preventDefault()
    const base = normaliseStation(address)
    if (!base) return
    setChecking(true)
    setError(null)
    try {
      await getStatus(base, STATION_APP.requestTimeoutMs)
      onFound(base)
    } catch (err) {
      setError(t('stationApp.failed', { error: err instanceof Error ? err.message : String(err) }))
    } finally {
      setChecking(false)
    }
  }

  return (
    <div
      dir={directionOf(i18n.language)}
      className="flex min-h-full items-center justify-center bg-paper p-5"
    >
      <div className="flex w-full max-w-md flex-col gap-4 rounded-lg border border-line bg-surface p-6 shadow-sm">
        <div className="flex items-center gap-2 text-ink">
          <Icon name="flame" size={26} filled className="text-ember" />
          <h1 className="text-xl font-semibold">{t('stationApp.title')}</h1>
        </div>
        <p className="text-sm text-ink-2">{t('stationApp.searchHelp')}</p>

        {searching ? (
          <p role="status" className="flex items-center gap-2 font-medium text-ink">
            <span aria-hidden className="eg-pulse inline-block size-2.5 rounded-full bg-ember" />
            {t('stationApp.searching')}
          </p>
        ) : (
          <>
            <p role="status" className="font-medium text-ember">
              {t('stationApp.notFound')}
            </p>
            <button
              type="button"
              onClick={searchAgain}
              className="h-12 rounded-md border border-line-strong text-base font-semibold text-ink"
            >
              {t('stationApp.retry')}
            </button>
            <form onSubmit={(e) => void submit(e)} className="flex flex-col gap-2">
              <label className="flex flex-col gap-1.5">
                <span className="text-sm font-medium text-ink">{t('stationApp.address')}</span>
                <input
                  dir="ltr"
                  type="text"
                  inputMode="url"
                  autoCapitalize="none"
                  autoCorrect="off"
                  spellCheck={false}
                  placeholder="http://172.20.10.3"
                  value={address}
                  onChange={(e) => setAddress(e.target.value)}
                  className="h-12 rounded-md border border-line-strong bg-surface px-3 text-base text-ink"
                />
              </label>
              <p className="text-xs text-ink-2">{t('stationApp.addressHelp')}</p>
              {error && (
                <p role="alert" className="rounded-md bg-ember-soft px-3 py-2 text-sm text-ember">
                  {error}
                </p>
              )}
              <button
                type="submit"
                disabled={checking}
                className="h-12 rounded-md bg-ember text-base font-semibold text-white disabled:opacity-60"
              >
                {checking ? t('stationApp.checking') : t('stationApp.connect')}
              </button>
            </form>
          </>
        )}
      </div>
    </div>
  )
}
