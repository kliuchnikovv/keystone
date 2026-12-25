import { beforeEach, describe, expect, it, vi } from 'vitest';

// The real module talks to the OS keychain. The mock also records the options
// it was called with: WHEN_PASSCODE_SET_THIS_DEVICE_ONLY is the whole point of
// this key, and an option that silently stops being passed is exactly the kind
// of regression nobody notices until a key turns up on a restored phone.
const store = new Map<string, string>();
const setCalls: Array<{ key: string; options: unknown }> = [];
vi.mock('expo-secure-store', () => ({
  WHEN_PASSCODE_SET_THIS_DEVICE_ONLY: 'WHEN_PASSCODE_SET_THIS_DEVICE_ONLY',
  getItemAsync: async (k: string) => store.get(k) ?? null,
  setItemAsync: async (k: string, v: string, options?: unknown) => {
    setCalls.push({ key: k, options });
    store.set(k, v);
  },
  deleteItemAsync: async (k: string) => {
    store.delete(k);
  },
}));

const { deviceKey, forgetDeviceKey, fingerprint, deviceKind } = await import('../src/devicekey');

describe('the device key', () => {
  beforeEach(() => {
    store.clear();
    setCalls.length = 0;
  });

  it('the first call makes a key and the second returns the same one', async () => {
    const a = await deviceKey();
    expect(a.pub).toHaveLength(32);
    expect(a.priv).toHaveLength(32);
    expect(setCalls).toHaveLength(1);

    const b = await deviceKey();
    expect(Array.from(b.pub)).toEqual(Array.from(a.pub));
    expect(Array.from(b.priv)).toEqual(Array.from(a.priv));
    // It was read, not made again: a new key would lock the phone out of the
    // home it was already allowed into.
    expect(setCalls).toHaveLength(1);
  });

  it('the key is stored so it cannot leave the device', async () => {
    await deviceKey();
    expect(setCalls[0]!.options).toMatchObject({
      keychainAccessible: 'WHEN_PASSCODE_SET_THIS_DEVICE_ONLY',
    });
  });

  it('forgetting it means the next call makes a new one', async () => {
    const a = await deviceKey();
    await forgetDeviceKey();
    const b = await deviceKey();
    expect(Array.from(b.pub)).not.toEqual(Array.from(a.pub));
  });

  it('the fingerprint matches the hub’s', () => {
    // The same literals as core/test/test_device_keys.cpp. The app recognises
    // itself in the hub's device list by deriving this from its own key, so if
    // the two ever disagree a person sees a list in which no phone is theirs.
    const keyN = (n: number) => Uint8Array.from({ length: 32 }, (_, i) => (i + n) & 0xff);
    expect(fingerprint(keyN(1))).toBe('269K-44P5-MDH6-HFZS');
    expect(fingerprint(keyN(2))).toBe('24QX-3X45-9K3S-RQ8R');
  });

  it('says what kind of device this is', () => {
    // A phone can bind a key to the hardware; a browser cannot, and the hub's
    // list says so rather than implying a safety the web build cannot give.
    expect(deviceKind).toBe('phone');
  });
});

describe('the browser build', () => {
  it('calls itself a browser, because it cannot bind the key to the device', async () => {
    // A separate assertion from the phone's, because the whole point of the
    // distinction is that the two must not be allowed to drift into claiming
    // the same thing.
    const web = await import('../src/devicekey.web');
    expect(web.deviceKind).toBe('browser');
    // The fingerprint is the same function on both: it is how the hub and the
    // app name the same device.
    const keyN = (n: number) => Uint8Array.from({ length: 32 }, (_, i) => (i + n) & 0xff);
    expect(web.fingerprint(keyN(1))).toBe('269K-44P5-MDH6-HFZS');
  });
});
