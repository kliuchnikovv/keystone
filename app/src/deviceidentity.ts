// The one device key this app uses, loaded once.
//
// Reading it is a trip to the keychain, and every connection needs it, so it
// is read once and kept. A test (or the first-time setup, which has no hub to
// talk to yet) can put one in place instead.
import { deviceKey, deviceKind, type DeviceKeyPair } from './devicekey';

let loaded: DeviceKeyPair | null = null;
let loading: Promise<DeviceKeyPair> | null = null;

/** What this device is, or null until it has been read. */
export function deviceIdentity(): DeviceKeyPair | null {
  return loaded;
}

/** Reads the key, making one on first use. Safe to call from several places. */
export function loadDeviceIdentity(): Promise<DeviceKeyPair> {
  if (loaded !== null) return Promise.resolve(loaded);
  loading ??= deviceKey().then((k) => {
    loaded = k;
    loading = null;
    return k;
  });
  return loading;
}

/** For tests: a fixed key, so a failure is the same one twice. */
export function setDeviceIdentity(pair: DeviceKeyPair | null): void {
  loaded = pair;
  loading = null;
}

export { deviceKind };
export type { DeviceKeyPair };
