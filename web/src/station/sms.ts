// Real SMS from the phone's SIM when the dispatcher confirms the resident alert (Android app only,
// android/.../SmsSenderPlugin.java). The numbers are personal data: they live in
// web/app-data/sms.local.json (git-ignored), e.g. {"to": ["+216XXXXXXXX", "+216YYYYYYYY"]},
// and are built into this phone's APK only. Without the file, no SMS is sent.

import { Capacitor, registerPlugin, type PluginListenerHandle } from '@capacitor/core'

export interface SmsStatus {
  key: string
  to: string
  status: 'sent' | 'delivered' | 'failed'
  error?: string
}

interface SmsSender {
  send(opts: {
    to: string[]
    text: string
  }): Promise<{ messages: { key: string; to: string; parts: number }[] }>
  addListener(event: 'sms', fn: (s: SmsStatus) => void): Promise<PluginListenerHandle>
}

const SmsSender = registerPlugin<SmsSender>('SmsSender')

// Optional file: an empty object when it does not exist.
const local = import.meta.glob<{ to?: string[] }>('../../app-data/sms.local.json', {
  eager: true,
  import: 'default',
})

/** The phone numbers the resident alert is also sent to by SMS (none in a browser). */
export function smsRecipients(): string[] {
  if (!Capacitor.isNativePlatform()) return []
  const cfg = Object.values(local)[0]
  return (cfg?.to ?? []).map((n) => n.replace(/\s+/g, '')).filter(Boolean)
}

/** "+216 •••• 47": enough to tell the two phones apart in the log, not the whole number. */
export function maskNumber(n: string): string {
  return `•••• ${n.slice(-2)}`
}

export async function sendSms(to: string[], text: string) {
  return SmsSender.send({ to, text })
}

export function onSmsStatus(fn: (s: SmsStatus) => void): Promise<PluginListenerHandle> {
  return SmsSender.addListener('sms', fn)
}
