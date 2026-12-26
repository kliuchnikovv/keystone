/**
 * This device's fingerprint, the way the hub prints it.
 *
 * The app needs it to mark its own row in the list of devices allowed into the
 * home. The hub deliberately does not mark it: a snapshot is one frame sent to
 * every client, so a "current" flag in it would be right for at most one of
 * them and wrong for the rest.
 */
import { useEffect, useState } from 'react';
import { fingerprint } from '../devicekeycore';
import { loadDeviceIdentity } from '../deviceidentity';

export function useDeviceFingerprint(): string | null {
  const [fp, setFp] = useState<string | null>(null);
  useEffect(() => {
    let alive = true;
    void loadDeviceIdentity().then(
      (k) => alive && setFp(fingerprint(k.pub)),
      // A device with no key of its own cannot be in the list, so there is
      // nothing to mark; the card simply marks no row.
      () => alive && setFp(null),
    );
    return () => {
      alive = false;
    };
  }, []);
  return fp;
}
