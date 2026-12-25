// The device key in a browser.
//
// A browser cannot bind a key to the hardware: there is no keychain to ask,
// and anything this page can read, any script on this origin can read. The
// hub's device list therefore calls a browser a browser (design doc §12) —
// the safety a phone's keychain gives is not something the web build can
// promise, and saying so is better than implying it.
//
// IndexedDB rather than localStorage: it holds the raw bytes without a text
// round-trip, and it is not shared with the page's other string storage. It is
// still only as private as the origin.
import { loadOrCreate, STORAGE_KEY, type DeviceKeyPair, type KeyStore } from './devicekeycore';

export { fingerprint, publicFrom, toHex, fromHex } from './devicekeycore';
export type { DeviceKeyPair } from './devicekeycore';

/** A browser cannot bind the key to the device, and the hub's list says so. */
export const deviceKind = 'browser' as const;

const DB = 'keystone';
const SHELF = 'devicekey';

function open(): Promise<IDBDatabase> {
  return new Promise((resolve, reject) => {
    const req = globalThis.indexedDB.open(DB, 1);
    req.onupgradeneeded = () => {
      if (!req.result.objectStoreNames.contains(SHELF)) req.result.createObjectStore(SHELF);
    };
    req.onsuccess = () => resolve(req.result);
    req.onerror = () => reject(req.error ?? new Error('indexedDB did not open'));
  });
}

function run<T>(mode: IDBTransactionMode, body: (s: IDBObjectStore) => IDBRequest<T>): Promise<T> {
  return open().then(
    (db) =>
      new Promise<T>((resolve, reject) => {
        const req = body(db.transaction(SHELF, mode).objectStore(SHELF));
        req.onsuccess = () => resolve(req.result);
        req.onerror = () => reject(req.error ?? new Error('indexedDB request failed'));
      }),
  );
}

const store: KeyStore = {
  async read() {
    const v = await run<unknown>('readonly', (s) => s.get(STORAGE_KEY) as IDBRequest<unknown>);
    return typeof v === 'string' ? v : null;
  },
  async write(hex) {
    await run('readwrite', (s) => s.put(hex, STORAGE_KEY) as IDBRequest<IDBValidKey>);
  },
  async clear() {
    await run('readwrite', (s) => s.delete(STORAGE_KEY) as IDBRequest<undefined>);
  },
};

export function deviceKey(): Promise<DeviceKeyPair> {
  return loadOrCreate(store);
}

export function forgetDeviceKey(): Promise<void> {
  return store.clear();
}
