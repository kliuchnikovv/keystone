// This device's own key, read once from the keychain.
//
// Reading it is asynchronous, and every sealed connection needs it, so a
// component that builds a client must wait for it rather than take its absence
// for "this phone has no key": a client built without one refuses its own hub
// as 'not_set_up', and the person is told their hub's certificate changed.
import { useEffect, useState } from 'react';
import { deviceIdentity, loadDeviceIdentity, type DeviceKeyPair } from '../deviceidentity';

/** The key, or null while it is still being read. */
export function useDeviceIdentity(): DeviceKeyPair | null {
  const [own, setOwn] = useState<DeviceKeyPair | null>(() => deviceIdentity());
  useEffect(() => {
    if (own !== null) return;
    let alive = true;
    void loadDeviceIdentity().then((k) => {
      if (alive) setOwn(k);
    }).catch(() => {
      // No keychain, or it refused: the connection will say 'not_set_up',
      // which is the honest answer — better than connecting unsealed.
    });
    return () => {
      alive = false;
    };
  }, [own]);
  return own;
}
