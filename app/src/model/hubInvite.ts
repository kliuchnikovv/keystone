// Compact QR payload for sharing hub access with another family phone.
//
// Format:
//   keystone:{"v":1,"u":"wss://192.168.0.33:8443/ws","t":"<token>","f":"AA:BB:..."}
//
// Prefixing with "keystone:" lets the scanner reject unrelated QR codes (such
// as Matter MT: codes or plain URLs) immediately and cleanly.
import { normalizeFingerprint } from '../protocol/fingerprint';
import { validateSettings, type Settings } from '../settings';

const PREFIX = 'keystone:';

interface InvitePayload {
  v: 1;
  u: string;
  t: string;
  f?: string;
}

/** Encode hub connection settings into a QR string for another phone. */
export function encodeHubInvite(s: Settings): string {
  const payload: InvitePayload = { v: 1, u: s.url.trim(), t: s.token };
  if (s.fingerprint) {
    const fp = normalizeFingerprint(s.fingerprint);
    if (fp) payload.f = fp;
  }
  return `${PREFIX}${JSON.stringify(payload)}`;
}

/** Decode a scanned hub-invite QR string back into validated Settings, or null. */
export function parseHubInvite(raw: string): Settings | null {
  const text = raw.trim();
  if (!text.startsWith(PREFIX)) return null;
  let parsed: unknown;
  try {
    parsed = JSON.parse(text.slice(PREFIX.length));
  } catch {
    return null;
  }
  if (!parsed || typeof parsed !== 'object') return null;
  const o = parsed as Record<string, unknown>;
  if (o.v !== 1 || typeof o.u !== 'string' || typeof o.t !== 'string') return null;

  const fpRaw = typeof o.f === 'string' ? o.f.trim() : '';
  const fp = fpRaw ? normalizeFingerprint(fpRaw) : undefined;
  if (fpRaw && !fp) return null;

  const settings: Settings = fp ? { url: o.u.trim(), token: o.t, fingerprint: fp } : { url: o.u.trim(), token: o.t };
  return validateSettings(settings) === null ? settings : null;
}
