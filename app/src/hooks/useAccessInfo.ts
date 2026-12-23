import { useCallback, useEffect, useState } from 'react';
import type { HubConnection } from './useHub';

export interface AccessInfo {
  token: string;
  fingerprint: string;
  remote: boolean;
  relay_url: string;
}

const cache = new WeakMap<HubConnection, AccessInfo>();
const inFlight = new WeakMap<HubConnection, Promise<AccessInfo | null>>();

function sameInfo(a: AccessInfo | null | undefined, b: AccessInfo): boolean {
  return (
    !!a &&
    a.token === b.token &&
    a.fingerprint === b.fingerprint &&
    a.remote === b.remote &&
    a.relay_url === b.relay_url
  );
}

async function fetchAccess(client: HubConnection): Promise<AccessInfo | null> {
  const existing = inFlight.get(client);
  if (existing) return existing;
  const p = client
    .req('access.get')
    .then((r) => {
      const next: AccessInfo = {
        token: String(r.token ?? ''),
        fingerprint: String(r.fingerprint ?? ''),
        remote: r.remote === true,
        relay_url: String(r.relay_url ?? ''),
      };
      cache.set(client, next);
      return next;
    })
    .catch(() => null)
    .finally(() => {
      inFlight.delete(client);
    });
  inFlight.set(client, p);
  return p;
}

/** Warm the per-connection cache once the hub is ready so Remote access / Access & family open without jumping. */
export function prefetchAccessInfo(client: HubConnection): void {
  if (cache.has(client) || inFlight.has(client)) return;
  void fetchAccess(client);
}

/** Cached `access.get` for this connection: renders immediately with the last known value, refreshes quietly. */
export function useAccessInfo(client: HubConnection): { info: AccessInfo | null; refresh: () => Promise<void> } {
  const [info, setInfo] = useState<AccessInfo | null>(() => cache.get(client) ?? null);

  const refresh = useCallback(async () => {
    const next = await fetchAccess(client);
    if (!next) return;
    setInfo((cur) => (sameInfo(cur, next) ? cur : next));
  }, [client]);

  useEffect(() => {
    const cached = cache.get(client) ?? null;
    setInfo(cached);
    void refresh();
  }, [client, refresh]);

  return { info, refresh };
}
