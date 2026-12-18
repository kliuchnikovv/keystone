// One-shot: open the hub's Matter commissioning window over the app protocol
// and print what comes back — the setup code to type into Apple Home and the
// QR payload to scan.
//
//   npm run matter-share -- --url ws://192.168.0.33:8080/ws --token <token>
//
// The window is opened on the Matter co-processor, which reads the device's
// own setup code out of CHIP, so the code is *not* in the answer to the
// request: it arrives a moment later, in the `matter` push.
import { HubClient } from '../src/protocol/client';
import { pinnedSocketFactory } from './pinned-socket';

function arg(name: string): string | undefined {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 1 ? process.argv[i + 1] : undefined;
}

const url = arg('url') ?? 'ws://127.0.0.1:8080/ws';
const token = arg('token') ?? 'dev-token';
const seconds = Number(arg('seconds') ?? '300');
const fingerprint = arg('fingerprint');

const client = new HubClient({
  url,
  token,
  clientName: 'matter-share',
  ...(url.startsWith('wss://')
    ? { socketFactory: pinnedSocketFactory, ...(fingerprint ? { pinnedFingerprint: fingerprint } : {}) }
    : {}),
});

client.subscribe(() => {
  const s = client.getSnapshot();
  const m = (s as unknown as { matter?: { share?: unknown } | null }).matter;
  if (m?.share) console.log('push matter (share):', JSON.stringify(m));
});

client.connect();

const waitReady = async () => {
  for (let i = 0; i < 100 && client.getSnapshot().status !== 'ready'; i++) {
    const st = client.getSnapshot().status;
    if (st === 'unauthorized' || st === 'incompatible') return false;
    await new Promise((r) => setTimeout(r, 100));
  }
  return client.getSnapshot().status === 'ready';
};

void (async () => {
  if (!(await waitReady())) {
    console.log('could not connect:', client.getSnapshot().status, client.getSnapshot().error);
    process.exit(1);
  }
  console.log('connected');

  const before = await client.req('matter.status');
  console.log('matter.status ->', JSON.stringify(before));

  const res = await client.req('matter.share', { seconds });
  console.log('matter.share ->', JSON.stringify(res));

  // The code comes with the push, a moment after the answer.
  await new Promise((r) => setTimeout(r, 5000));

  const after = await client.req('matter.status');
  console.log('matter.status (after) ->', JSON.stringify(after));
  process.exit(0);
})();
