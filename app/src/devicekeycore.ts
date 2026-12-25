// The part of the device key that is the same everywhere: making one, deriving
// the fingerprint a person reads, and the storage contract. The platform
// modules (devicekey.ts, devicekey.web.ts) supply the storage and say what
// kind of device this is.
import { sha256 } from '@noble/hashes/sha2.js';
import { x25519 } from '@noble/curves/ed25519.js';

export interface DeviceKeyPair {
  priv: Uint8Array;
  pub: Uint8Array;
}

/** What the platform module has to provide. */
export interface KeyStore {
  read(): Promise<string | null>;
  write(hexPriv: string): Promise<void>;
  clear(): Promise<void>;
}

export const STORAGE_KEY = 'keystone.devicekey';

// The same alphabet as the hub's setup code (core/setup_mode.hpp): no 0/O and
// no 1/I/L, because a person reads this aloud to tell one phone from another.
const ALPHABET = '23456789ABCDEFGHJKMNPQRSTUVWXYZ';

/**
 * The fingerprint of a public key: a mirror of `core::DeviceKeys::fingerprint`.
 * The hub never sends the keys themselves, so this is how the app recognises
 * itself — and names a device it wants revoked. Four groups of four characters.
 *
 * The first nine bytes of SHA-256(key), read as one big-endian number and
 * written out base-31. Nine bytes is 72 bits, which needs BigInt here; the hub
 * does the same long division in 64-bit halves.
 */
export function fingerprint(pub: Uint8Array): string {
  const digest = sha256(pub);
  let n = 0n;
  for (let i = 0; i < 9; i++) n = (n << 8n) | BigInt(digest[i]!);
  const sym: string[] = new Array(16).fill('');
  for (let i = 15; i >= 0; i--) {
    sym[i] = ALPHABET[Number(n % 31n)]!;
    n /= 31n;
  }
  let out = '';
  for (let i = 0; i < 16; i++) {
    if (i > 0 && i % 4 === 0) out += '-';
    out += sym[i];
  }
  return out;
}

export function toHex(b: Uint8Array): string {
  let s = '';
  for (const x of b) s += x.toString(16).padStart(2, '0');
  return s;
}

export function fromHex(hex: string): Uint8Array | null {
  if (hex.length % 2 !== 0 || !/^[0-9a-fA-F]*$/.test(hex)) return null;
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = Number.parseInt(hex.slice(i * 2, i * 2 + 2), 16);
  return out;
}

export function publicFrom(priv: Uint8Array): Uint8Array {
  return x25519.getPublicKey(priv);
}

function newSecret(): Uint8Array {
  const u = x25519.utils as { randomSecretKey?: () => Uint8Array; randomPrivateKey?: () => Uint8Array };
  return (u.randomSecretKey ?? u.randomPrivateKey)!();
}

/**
 * The key this device is known by, making one on first use.
 *
 * A key that is remade is a device the hub no longer knows, so a read that
 * returns something unusable is NOT quietly replaced: it is reported, and the
 * caller decides. The one case where a new key is right is when there was
 * nothing stored at all.
 */
export async function loadOrCreate(store: KeyStore): Promise<DeviceKeyPair> {
  const stored = await store.read();
  if (stored !== null && stored !== '') {
    const priv = fromHex(stored.trim());
    if (priv !== null && priv.length === 32) return { priv, pub: publicFrom(priv) };
    throw new Error('the stored device key is damaged; forget it to make a new one');
  }
  const priv = newSecret();
  await store.write(toHex(priv));
  return { priv, pub: publicFrom(priv) };
}
