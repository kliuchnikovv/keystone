// A keychain that lives in memory, for tests. The real one needs a device.
// The accessibility flag is recorded rather than ignored, so a test can still
// check that the device key asks for the right one.
const store = new Map<string, string>();
export const lastOptions: { value: unknown } = { value: undefined };

export const WHEN_PASSCODE_SET_THIS_DEVICE_ONLY = 'WHEN_PASSCODE_SET_THIS_DEVICE_ONLY';

export async function getItemAsync(key: string): Promise<string | null> {
  return store.get(key) ?? null;
}
export async function setItemAsync(key: string, value: string, options?: unknown): Promise<void> {
  lastOptions.value = options;
  store.set(key, value);
}
export async function deleteItemAsync(key: string): Promise<void> {
  store.delete(key);
}
