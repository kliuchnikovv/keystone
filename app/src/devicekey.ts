// The device key on a phone: in the OS keychain, bound to this device.
//
// `WHEN_PASSCODE_SET_THIS_DEVICE_ONLY` is the customer's decision (design doc
// §11): the key does not go into an iCloud or Android backup, so restoring a
// backup onto another phone does not carry the right to open this home with
// it. The cost is that it is gone if the phone is wiped — which is the point,
// and the hub can let the next phone in.
import * as SecureStore from 'expo-secure-store';
import { loadOrCreate, STORAGE_KEY, type DeviceKeyPair, type KeyStore } from './devicekeycore';

export { fingerprint, publicFrom, toHex, fromHex } from './devicekeycore';
export type { DeviceKeyPair } from './devicekeycore';

/** A phone can bind a key to the hardware, and the hub's list says so. */
export const deviceKind = 'phone' as const;

const store: KeyStore = {
  read: () => SecureStore.getItemAsync(STORAGE_KEY),
  write: (hex) =>
    SecureStore.setItemAsync(STORAGE_KEY, hex, {
      keychainAccessible: SecureStore.WHEN_PASSCODE_SET_THIS_DEVICE_ONLY,
    }),
  clear: () => SecureStore.deleteItemAsync(STORAGE_KEY),
};

export function deviceKey(): Promise<DeviceKeyPair> {
  return loadOrCreate(store);
}

export function forgetDeviceKey(): Promise<void> {
  return store.clear();
}
