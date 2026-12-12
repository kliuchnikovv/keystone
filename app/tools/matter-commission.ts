// One-shot: send `matter.commission` over the app protocol and print what the
// hub answers (and the `matter` push that follows).
//
//   npm run matter-commission -- --url ws://192.168.0.33:8080/ws --token <token> \
//       --payload <hex>
import { HubClient } from '../src/protocol/client';
import { pinnedSocketFactory } from './pinned-socket';

function arg(name: string): string | undefined {
  const i = process.argv.indexOf(`--${name}`);
  return i >= 1 ? process.argv[i + 1] : undefined;
}

const url = arg('url') ?? 'ws://127.0.0.1:8080/ws';
const token = arg('token') ?? 'dev-token';
const payload = arg('payload') ?? '';
const kind = Number(arg('kind') ?? '2');
const seconds = Number(arg('seconds') ?? '20');
const fingerprint = arg('fingerprint');

const client = new HubClient({
  url,
  token,
  clientName: 'matter-test',
  ...(url.startsWith('wss://')
    ? { socketFactory: pinnedSocketFactory, ...(fingerprint ? { pinnedFingerprint: fingerprint } : {}) }
    : {}),
});

client.subscribe(() => {
  const s = client.getSnapshot();
  const m = (s as unknown as { matter?: unknown }).matter;
  if (m !== undefined) console.log('push matter:', JSON.stringify(m));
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

  const status = await client.req('matter.status');
  console.log('matter.status ->', JSON.stringify(status));

  const res = await client.req('matter.commission', { kind, payload });
  console.log('matter.commission ->', JSON.stringify(res));

  await new Promise((r) => setTimeout(r, seconds * 1000));
  const after = await client.req('matter.status');
  console.log('matter.status (after) ->', JSON.stringify(after));
  process.exit(0);
})();
