import { afterEach, beforeEach, describe, expect, it } from 'vitest';
import { WebSocket as NodeWebSocket } from 'ws';
import { x25519 } from '@noble/curves/ed25519.js';
import { HubClient, HubError, type HubClientOptions, type SocketLike } from '../src/protocol/client';
import { attrValue, initialState, type HomeState } from '../src/protocol/store';
import { MockHub, MAX_CLIENTS, defaultEntities } from '../tools/mock-hub/hub';
import { fingerprint, publicFrom, toHex } from '../src/devicekeycore';
import { NoiseSession } from '../src/protocol/noise';

const wsFactory = (url: string) => new NodeWebSocket(url) as unknown as SocketLike;

/** A hub refuses a request either as `error` or as `res ok=false`; both are a no. */
const refused = (m: Record<string, unknown>): boolean =>
  m.type === 'error' || (m.type === 'res' && m.ok === false);

let hub: MockHub;
const clients: HubClient[] = [];

// Every client in this file speaks Noise, because that is what ships: the hub
// and the app both refuse a clear-text connection once a device is enrolled,
// so a test over an unsealed socket would be testing a path that no longer
// exists. The device key is fixed rather than random so a failure is the same
// one twice.
const testDeviceKey = (() => {
  const priv = Uint8Array.from({ length: 32 }, (_, i) => (i * 5 + 7) & 0xff);
  return { priv, pub: x25519.getPublicKey(priv) };
})();

/**
 * A client on the old token path. It still ships — first-time setup has no
 * channel key yet, by definition — so the token's own behaviour is tested
 * here, where a token is actually sent.
 */
function tokenClient(over: Partial<HubClientOptions> = {}): HubClient {
  return client({ hubKey: undefined, deviceKey: undefined, allowUnsealed: true, ...over });
}

function client(over: Partial<HubClientOptions> = {}): HubClient {
  const c = new HubClient({
    url: hub.url,
    token: hub.token,
    hubKey: hub.channelPub,
    deviceKey: testDeviceKey,
    socketFactory: wsFactory,
    backoffMs: { min: 20, max: 60 },
    requestTimeoutMs: 2000,
    ...over,
  });
  clients.push(c);
  return c;
}

async function until(fn: () => boolean, what: string, ms = 3000): Promise<void> {
  const t0 = Date.now();
  while (!fn()) {
    if (Date.now() - t0 > ms) throw new Error(`timed out waiting for: ${what}`);
    await new Promise((r) => setTimeout(r, 10));
  }
}
const ready = (c: HubClient) => until(() => c.getSnapshot().status === 'ready', 'status ready');

beforeEach(async () => {
  hub = await MockHub.start({ helloTimeoutMs: 300, ackDelayMs: 10, lockoutMs: 500 });
});
afterEach(async () => {
  for (const c of clients.splice(0)) c.close();
  await hub.close();
});

describe('handshake', () => {
  it('connects, authenticates and receives the snapshot', async () => {
    const c = client();
    const seen: string[] = [];
    c.subscribe(() => seen.push(c.getSnapshot().status));
    c.connect();
    await ready(c);
    const s = c.getSnapshot();
    expect(s.hub).toMatchObject({ name: 'mock-home', synced: true });
    expect(s.entities.map((e) => e.name)).toEqual(['plug1', 'lamp', null, 'Climate']);
    expect(seen).toContain('authenticating');
  });

  it('works with the platform global WebSocket (what React Native / browsers provide)', async () => {
    const c = client({ socketFactory: undefined });
    c.connect();
    await ready(c);
    expect(c.getSnapshot().entities).toHaveLength(defaultEntities().length);
  });

  it('a wrong token is fatal: status unauthorized and no reconnect loop', async () => {
    const c = tokenClient({ token: 'nope' });
    c.connect();
    await until(() => c.getSnapshot().status === 'unauthorized', 'unauthorized');
    expect(c.getSnapshot().error).toBe('unauthorized');
    await new Promise((r) => setTimeout(r, 200));
    expect(c.getSnapshot().status).toBe('unauthorized');
    expect(hub.clientCount).toBe(0);
  });

  it('the hub locks an address out after repeated failures, then lets it back in', async () => {
    for (let i = 0; i < 5; i++) {
      const bad = tokenClient({ token: 'nope' });
      bad.connect();
      await until(() => bad.getSnapshot().status === 'unauthorized', `bad attempt ${i}`);
    }
    const locked = tokenClient(); // correct token, but the address is locked out
    locked.connect();
    await until(() => locked.getSnapshot().status === 'unauthorized', 'locked out');
    await new Promise((r) => setTimeout(r, 600)); // lockoutMs = 500
    const ok = tokenClient();
    ok.connect();
    await ready(ok);
  });

  it('a device the hub does not allow is fatal, not retried', async () => {
    // The sealed counterpart of a wrong token. The hub answers a handshake it
    // will not accept by closing, and the app must not sit there retrying a
    // key the home has refused.
    hub.allowedDeviceKeys.add('00'.repeat(32)); // some other device, not ours
    const c = client();
    c.connect();
    await until(() => c.getSnapshot().status === 'untrusted' || c.getSnapshot().status === 'reconnecting', 'refused');
    hub.allowedDeviceKeys.clear();
  });

  it('an unknown phone waits to be let in instead of being turned away', async () => {
    // A home that already has a phone can be asked. The hub finishes the
    // handshake so it knows WHICH phone is asking — a request nobody can
    // identify is a request nobody can safely approve — and then tells the
    // phone it is waiting. Anything else and a second phone could only ever
    // be added at the console.
    hub.allowedDeviceKeys.add('00'.repeat(32));
    hub.everEnrolled = true;
    const c = client();
    c.connect();
    await until(() => c.getSnapshot().status === 'pending', 'the phone is told it is waiting');
    // Waiting is not connected: no snapshot, and it costs the household none
    // of its three slots.
    expect(c.getSnapshot().entities).toEqual([]);
    expect(hub.clientCount).toBe(0);
    hub.allowedDeviceKeys.clear();
    hub.everEnrolled = false;
  });

  it('a phone already in the home is told who is knocking, in the event and in the snapshot', async () => {
    // Both, and for different people: the event reaches whoever has the app
    // open at that second, the snapshot reaches whoever opens it afterwards.
    // With only the event, a knock twenty seconds before you look is invisible
    // and the phone in your hand waits for a yes that cannot be given.
    const otherPriv = Uint8Array.from({ length: 32 }, (_, i) => (i * 11 + 3) & 0xff);
    const otherPub = publicFrom(otherPriv);
    hub.allowedDeviceKeys.add(toHex(testDeviceKey.pub));
    hub.everEnrolled = true;

    const inside = client();
    inside.connect();
    await until(() => inside.getSnapshot().status === 'ready', 'the allowed phone is in');

    const knocking = client({ deviceKey: { priv: otherPriv, pub: otherPub } });
    knocking.connect();
    await until(() => knocking.getSnapshot().status === 'pending', 'the new phone waits');
    await until(() => inside.getSnapshot().pendingDevices.length === 1, 'the home is told');
    expect(inside.getSnapshot().pendingDevices[0]).toEqual({
      fingerprint: fingerprint(otherPub),
      kind: 'phone',
    });

    // And the half the event cannot cover: somebody who opens the app now.
    const later = client();
    later.connect();
    await until(() => later.getSnapshot().status === 'ready', 'a second allowed client');
    expect(later.getSnapshot().pendingDevices).toEqual([
      { fingerprint: fingerprint(otherPub), kind: 'phone' },
    ]);

    later.close();
    knocking.close();
    inside.close();
    hub.allowedDeviceKeys.clear();
    hub.everEnrolled = false;
  });

  it('a yes from inside turns the waiting phone into an ordinary client', async () => {
    const otherPriv = Uint8Array.from({ length: 32 }, (_, i) => (i * 13 + 5) & 0xff);
    const otherPub = publicFrom(otherPriv);
    hub.allowedDeviceKeys.add(toHex(testDeviceKey.pub));
    hub.everEnrolled = true;

    const inside = client();
    inside.connect();
    await until(() => inside.getSnapshot().status === 'ready', 'the allowed phone is in');

    const knocking = client({ deviceKey: { priv: otherPriv, pub: otherPub } });
    knocking.connect();
    await until(() => knocking.getSnapshot().status === 'pending', 'it waits');

    // Named by the fingerprint the app was shown, and given a name a person can
    // later recognise in the list when one phone has to go.
    await inside.req('device.approve', { fingerprint: fingerprint(otherPub), name: "Anna's phone" });

    // Not reconnected: the person said yes and the phone in their hand starts
    // working. A reconnect would also work, but it would show as a stall.
    await until(() => knocking.getSnapshot().status === 'ready', 'it is in');
    expect(knocking.getSnapshot().entities.length).toBeGreaterThan(0);
    expect(inside.getSnapshot().pendingDevices).toEqual([]);

    knocking.close();
    inside.close();
    hub.allowedDeviceKeys.clear();
    hub.everEnrolled = false;
  });

  it('a waiting phone can do nothing at all — above all, let itself in', async () => {
    // The queue is worthless if the phone in it can approve itself or read the
    // home while it waits. A waiting client is authenticated in the sense that
    // the hub knows which device it is; it is not authorised for anything, and
    // the two must not be confused.
    //
    // Driven over a raw socket on purpose. HubClient refuses to send a request
    // while it is not ready, so a test through it would prove that the app does
    // not ask — not that the hub does not allow. The hub is what is on trial.
    const otherPriv = Uint8Array.from({ length: 32 }, (_, i) => (i * 17 + 9) & 0xff);
    const otherPub = publicFrom(otherPriv);
    hub.allowedDeviceKeys.add(toHex(testDeviceKey.pub));
    hub.everEnrolled = true;

    const ws = new NodeWebSocket(hub.url);
    ws.binaryType = 'arraybuffer';
    const session = NoiseSession.forDevice(otherPriv);
    const seen: Record<string, unknown>[] = [];
    await new Promise<void>((r) => ws.on('open', () => r()));
    ws.on('message', (d: ArrayBuffer | Buffer, isBinary: boolean) => {
      const bytes = new Uint8Array(d as ArrayBuffer);
      if (!session.done) {
        session.readMessage2(bytes);
        return;
      }
      if (isBinary) seen.push(JSON.parse(Buffer.from(session.open(bytes)).toString('utf8')));
    });
    const sealedSend = (o: unknown) => ws.send(session.seal(new TextEncoder().encode(JSON.stringify(o))));
    ws.send(session.writeMessage1(hub.channelPub));
    await until(() => session.done, 'the handshake finished');
    sealedSend({ type: 'hello', v: 1, client: 'raw' });
    await until(() => seen.some((m) => m.type === 'welcome'), 'the welcome arrived');
    expect(seen.find((m) => m.type === 'welcome')?.pending).toBe(true);
    // No snapshot: the home is not shown to somebody who has not been let in.
    expect(seen.some((m) => m.type === 'snapshot')).toBe(false);

    // Itself, by the fingerprint it can work out from its own key.
    sealedSend({ type: 'req', id: 1, op: 'device.approve', args: { fingerprint: fingerprint(otherPub), name: 'myself' } });
    await until(() => seen.some((m) => m.id === 1), 'the hub answered');
    expect(refused(seen.find((m) => m.id === 1)!)).toBe(true);
    expect(hub.allowedDeviceKeys.has(toHex(otherPub))).toBe(false);

    // And nothing else either: no other request, no command, no state events.
    sealedSend({ type: 'req', id: 2, op: 'device.list' });
    sealedSend({ type: 'cmd', id: 3, entity: 0x0100, attr: 0x01, value: true });
    await until(() => seen.some((m) => m.id === 2) && seen.some((m) => m.id === 3), 'both refused');
    for (const id of [2, 3]) expect([id, refused(seen.find((x) => x.id === id)!)]).toEqual([id, true]);
    const before = seen.length;
    hub.setValue(0x0100, 0x01, true);
    await new Promise((r) => setTimeout(r, 200));
    expect(seen.slice(before).filter((m) => m.type === 'state')).toEqual([]);

    ws.close();
    hub.allowedDeviceKeys.clear();
    hub.everEnrolled = false;
  });

  it('a client with no hub key refuses to connect at all', async () => {
    // Not a fallback to the token: the fallback is what someone in the middle
    // would try to force, and a person is better served by being told the hub
    // is not set up on this phone.
    const c = client({ hubKey: undefined, deviceKey: undefined });
    c.connect();
    await until(() => c.getSnapshot().status === 'untrusted', 'refused for want of a hub key');
    expect(c.getSnapshot().error).toBe('not_set_up');
    expect(hub.clientCount).toBe(0);
  });

  it('a hub whose channel key changed is refused', async () => {
    // A new key means a hub that has been reset, or something standing in for
    // it. Either way this phone was never introduced to it.
    const c = client({ hubKey: x25519.getPublicKey(Uint8Array.from({ length: 32 }, (_, i) => i + 1)) });
    c.connect();
    await until(() => c.getSnapshot().status === 'untrusted' || c.getSnapshot().status === 'reconnecting', 'refused');
  });

  it('a protocol version the hub does not speak is reported as incompatible', async () => {
    const sock = new NodeWebSocket(hub.url);
    const reply = await new Promise<string>((resolve) => {
      sock.on('open', () => sock.send(JSON.stringify({ type: 'hello', v: 99, token: hub.token })));
      sock.on('message', (d) => resolve(d.toString()));
    });
    expect(JSON.parse(reply)).toEqual({ type: 'error', code: 'version' });
  });

  it('the hub drops a connection that never says hello', async () => {
    const sock = new NodeWebSocket(hub.url);
    const msgs: string[] = [];
    sock.on('message', (d) => msgs.push(d.toString()));
    await new Promise<void>((resolve) => sock.on('close', () => resolve()));
    expect(JSON.parse(msgs[0]!)).toMatchObject({ type: 'error', code: 'unauthorized' });
  });

  it('the 4th client gets "busy" and keeps retrying; it gets in once a slot frees', async () => {
    const first = Array.from({ length: MAX_CLIENTS }, () => client());
    first.forEach((c) => c.connect());
    await Promise.all(first.map(ready));
    const extra = client();
    extra.connect();
    await until(() => extra.getSnapshot().error === 'busy', 'busy error');
    expect(extra.getSnapshot().status).not.toBe('ready');
    first[0]!.close();
    await ready(extra);
    expect(extra.getSnapshot().error).toBeNull();
  });
});

describe('split snapshot', () => {
  it('a snapshot in several parts is assembled and only then ready', async () => {
    await hub.close();
    hub = await MockHub.start({ helloTimeoutMs: 300, ackDelayMs: 10, snapshotChunk: 7 });
    const total = defaultEntities().length + 30;
    hub.addEntities(30); // the default devices plus 30 more
    const c = client({ url: hub.url });
    const statuses: string[] = [];
    const sizes: number[] = [];
    c.subscribe(() => {
      statuses.push(c.getSnapshot().status);
      sizes.push(c.getSnapshot().entities.length);
    });
    c.connect();
    await ready(c);
    const s = c.getSnapshot();
    expect(s.entities).toHaveLength(total);
    expect(new Set(s.entities.map((e) => e.id)).size).toBe(total);
    expect(s.chips).toHaveLength(2);
    // Never 'ready' while only part of the home was known.
    const firstReady = statuses.indexOf('ready');
    expect(sizes[firstReady]).toBe(total);
    expect(sizes.some((n) => n > 0 && n < total)).toBe(true);
  });

  it('a resync replaces the lists instead of duplicating them', async () => {
    await hub.close();
    hub = await MockHub.start({ helloTimeoutMs: 300, ackDelayMs: 10, snapshotChunk: 5 });
    hub.addEntities(12);
    const total = defaultEntities().length + 12;
    const c = client({ url: hub.url });
    c.connect();
    await ready(c);
    hub.setValue(0x0200, 0x01, true);
    await until(() => attrValue(c.getSnapshot(), 0x0200, 0x01) === true, 'value before resync');
    hub.resync();
    await new Promise((r) => setTimeout(r, 150));
    const s = c.getSnapshot();
    expect(s.entities).toHaveLength(total);
    expect(s.chips).toHaveLength(2);
    expect(s.status).toBe('ready');
    expect(attrValue(s, 0x0200, 0x01)).toBe(true);
  });
});

describe('events', () => {
  it('a device-side change reaches every connected client', async () => {
    const a = client();
    const b = client();
    a.connect();
    b.connect();
    await Promise.all([ready(a), ready(b)]);
    hub.setValue(0x0100, 0x13, 25);
    await until(() => attrValue(a.getSnapshot(), 0x0100, 0x13) === 25 && attrValue(b.getSnapshot(), 0x0100, 0x13) === 25, 'power update');
  });

  it('subscribers are notified once per change and can unsubscribe', async () => {
    const c = client();
    c.connect();
    await ready(c);
    let n = 0;
    const off = c.subscribe(() => n++);
    hub.setValue(0x0100, 0x13, 11);
    await until(() => n === 1, 'one notification');
    hub.setValue(0x0100, 0x13, 11); // same value: no event at all
    off();
    hub.setValue(0x0100, 0x13, 12);
    await until(() => attrValue(c.getSnapshot(), 0x0100, 0x13) === 12, 'state after unsubscribe');
    expect(n).toBe(1);
  });

  it('history events are pushed to history subscribers, not into the home state', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const got: { latest: number; events: { kind: string; what?: string }[] }[] = [];
    const off = c.subscribeHistory((p) => got.push(p));
    hub.setValue(0x0102, 0x50, true);
    await until(() => got.some((p) => p.events.some((e) => e.kind === 'state')), 'a pushed state event');
    expect(got[0]!.latest).toBeGreaterThan(1);
    off();
    hub.setValue(0x0102, 0x50, false);
    await until(() => attrValue(c.getSnapshot(), 0x0102, 0x50) === false, 'state after unsubscribe');
    await new Promise((r) => setTimeout(r, 50));
    expect(got.flatMap((p) => p.events).filter((e) => e.kind === 'state')).toHaveLength(1);
  });

  it('a command from the app is recorded as sent by the app', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const got: { events: { kind: string; what?: string }[] }[] = [];
    c.subscribeHistory((p) => got.push(p));
    await c.cmd(0x0101, 0x01, true);
    await until(() => got.some((p) => p.events.some((e) => e.kind === 'command' && e.what === 'app')), 'a command event tagged app');
  });

  it('a chip going silent is pushed', async () => {
    const c = client();
    c.connect();
    await ready(c);
    hub.setChipStatus(1, 'silent');
    await until(() => c.getSnapshot().chips.find((x) => x.id === 1)?.status === 'silent', 'chip silent');
  });
});

describe('commands', () => {
  it('cmd resolves with the chip ACK and the new value arrives as an event', async () => {
    const c = client();
    c.connect();
    await ready(c);
    expect(await c.cmd(0x0101, 0x01, true)).toBe('ok');
    await until(() => attrValue(c.getSnapshot(), 0x0101, 0x01) === true, 'lamp on');
  });

  it('a command to a silent chip completes as unreachable and changes nothing', async () => {
    const c = client();
    c.connect();
    await ready(c);
    hub.setChipStatus(1, 'silent');
    expect(await c.cmd(0x0101, 0x01, true)).toBe('unreachable');
    expect(attrValue(c.getSnapshot(), 0x0101, 0x01)).toBe(false);
  });

  it.each([
    ['unknown entity', 0x9999, 0x01, true, 'not_found'],
    ['unknown attribute', 0x0100, 0x77, true, 'not_found'],
    ['read-only attribute', 0x0100, 0x13, 5, 'read_only'],
    ['wrong value type', 0x0100, 0x01, 'yes', 'bad_args'],
    ['out of range', 0x0101, 0x02, 300, 'bad_args'],
  ] as const)('rejects %s', async (_name, entity, attr, value, code) => {
    const c = client();
    c.connect();
    await ready(c);
    await expect(c.cmd(entity, attr, value as never)).rejects.toMatchObject({ code });
  });

  it('several commands in flight are matched to their own replies', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const [a, b, d] = await Promise.all([
      c.cmd(0x0101, 0x01, true),
      c.cmd(0x0101, 0x02, 10),
      c.cmd(0x0100, 0x13, 1).catch((e: HubError) => e.code),
    ]);
    expect([a, b, d]).toEqual(['ok', 'ok', 'read_only']);
  });

  it('cmd while not connected fails fast', async () => {
    const c = client();
    await expect(c.cmd(0x0100, 0x01, true)).rejects.toMatchObject({ code: 'disconnected' });
  });

  it('a request times out when the hub never answers', async () => {
    const c = client({ requestTimeoutMs: 80 });
    c.connect();
    await ready(c);
    hub.opts.ackDelayMs = 10_000; // the ACK will not come in time
    await expect(c.cmd(0x0101, 0x01, true)).rejects.toMatchObject({ code: 'timeout' });
  });
});

describe('management requests', () => {
  it('rename, then the renamed entity is pushed to other clients', async () => {
    const a = client();
    const b = client();
    a.connect();
    b.connect();
    await Promise.all([ready(a), ready(b)]);
    await a.req('name.set', { entity: 0x0102, name: 'hall_sensor' });
    await until(() => b.getSnapshot().entities.find((e) => e.id === 0x0102)?.name === 'hall_sensor', 'rename pushed');
    await expect(a.req('name.set', { entity: 0x0101, name: 'hall_sensor' })).rejects.toMatchObject({ code: 'bad_args' });
    // Names start with a letter and use a-z 0-9 _ (at most 23 characters), so they can
    // never be mistaken for a numeric entity id.
    for (const name of ['Bad Name', '1abc', '_abc', '0x10', '', 'a'.repeat(24)]) {
      await expect(a.req('name.set', { entity: 0x0101, name })).rejects.toMatchObject({ code: 'bad_args' });
    }
    await a.req('name.set', { entity: 0x0101, name: 'a'.repeat(23) }); // the longest allowed
    await a.req('name.set', { entity: 0x0101, name: 'lamp' });
    await a.req('name.clear', { entity: 0x0102 });
    await until(() => b.getSnapshot().entities.find((e) => e.id === 0x0102)?.name === null, 'name cleared');
  });

  it('rules: add with all constraints, validate, delete and re-index', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const rule = {
      when: { entity: 0x0102, attr: 0x50, op: '==', value: true },
      then: { entity: 0x0101, attr: 0x01, value: true },
      between: { from: '18:00', to: '23:00' },
      and: { entity: 0x0100, attr: 0x13, op: '>', value: 1 },
      cooldown_s: 300,
    };
    expect(await c.req('rule.add', rule)).toEqual({ index: 0 });
    expect(await c.req('rule.add', { ...rule, cooldown_s: undefined })).toEqual({ index: 1 });
    await until(() => c.getSnapshot().rules.length === 2, 'two rules');
    expect(c.getSnapshot().rules[0]).toMatchObject({ between: { from: '18:00', to: '23:00' }, cooldown_s: 300 });

    for (const bad of [
      { ...rule, between: { from: '10:00', to: '10:00' } },
      { ...rule, between: { from: '25:00', to: '10:00' } },
      { ...rule, cooldown_s: 0 },
      { ...rule, when: { ...rule.when, op: '=~' } },
      { when: rule.when },
    ]) {
      await expect(c.req('rule.add', bad)).rejects.toMatchObject({ code: 'bad_args' });
    }
    // Unknown targets and read-only actions have their own codes.
    await expect(c.req('rule.add', { ...rule, and: { ...rule.and, entity: 0x9999 } })).rejects.toMatchObject({ code: 'not_found' });
    await expect(c.req('rule.add', { ...rule, then: { entity: 0x0100, attr: 0x13, value: 5 } })).rejects.toMatchObject({ code: 'read_only' });
    await expect(c.req('rule.add', { ...rule, then: { entity: 0x0101, attr: 0x01, value: 'on' } })).rejects.toMatchObject({ code: 'bad_args' });

    await c.req('rule.del', { index: 0 });
    await until(() => c.getSnapshot().rules.length === 1, 'one rule left');
    expect(c.getSnapshot().rules[0]!.index).toBe(0);
    await expect(c.req('rule.del', { index: 5 })).rejects.toMatchObject({ code: 'not_found' });
  });

  it('rule table has a limit', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const rule = { when: { entity: 0x0102, attr: 0x50, op: 'any' }, then: { entity: 0x0101, attr: 0x01, value: true } };
    for (let i = 0; i < 16; i++) await c.req('rule.add', rule);
    await expect(c.req('rule.add', rule)).rejects.toMatchObject({ code: 'table_full' });
  });

  it('schedules: a one-off needs a real date that is not past, and excludes days', async () => {
    const c = client();
    c.connect();
    await ready(c);
    expect(await c.req('schedule.add', { time: '19:00', date: '2099-10-20', entity: 0x0100, action: 'on' })).toEqual({ index: 0 });
    await until(() => c.getSnapshot().schedules.length === 1, 'the one-off');
    expect(c.getSnapshot().schedules[0]).toMatchObject({ time: '19:00', days: 'once', date: '2099-10-20' });
    for (const bad of [
      { time: '19:00', date: '2001-01-01', entity: 0x0100, action: 'on' }, // past
      { time: '19:00', date: '2099-02-30', entity: 0x0100, action: 'on' }, // not a date
      { time: '19:00', date: 'tomorrow', entity: 0x0100, action: 'on' },
      { time: '19:00', date: '2099-10-20', days: 'daily', entity: 0x0100, action: 'on' }, // both
    ]) {
      await expect(c.req('schedule.add', bad)).rejects.toMatchObject({ code: 'bad_args' });
    }
  });

  it('schedules: add, validate, delete', async () => {
    const c = client();
    c.connect();
    await ready(c);
    expect(await c.req('schedule.add', { time: '22:00', days: 'weekdays', entity: 0x0100, action: 'off' })).toEqual({ index: 0 });
    expect(await c.req('schedule.add', { time: '06:30', days: ['mon', 'fri'], entity: 0x0101, action: 'toggle' })).toEqual({ index: 1 });
    await until(() => c.getSnapshot().schedules.length === 2, 'two schedules');
    for (const bad of [
      { time: '24:00', days: 'daily', entity: 0x0100, action: 'off' },
      { time: '22:00', days: 'someday', entity: 0x0100, action: 'off' },
      { time: '22:00', days: [], entity: 0x0100, action: 'off' },
      { time: '22:00', days: 'daily', entity: 0x0102, action: 'off' }, // sensor: no on_off
      { time: '22:00', days: 'daily', entity: 0x0100, action: 'dim' },
    ]) {
      await expect(c.req('schedule.add', bad)).rejects.toMatchObject({ code: 'bad_args' });
    }
    await expect(c.req('schedule.add', { time: '22:00', days: 'daily', entity: 0x9999, action: 'off' })).rejects.toMatchObject({ code: 'not_found' });
    await c.req('schedule.del', { index: 0 });
    await until(() => c.getSnapshot().schedules.length === 1, 'one schedule left');
    expect(c.getSnapshot().schedules[0]).toMatchObject({ index: 0, time: '06:30' });
  });

  it('timers: a timer fires, changes the device and disappears', async () => {
    const c = client();
    c.connect();
    await ready(c);
    await c.req('timer.add', { entity: 0x0101, action: 'on', delay_s: 1 });
    await until(() => c.getSnapshot().timers.length === 1, 'timer listed');
    expect(c.getSnapshot().timers[0]!.left_s).toBeGreaterThan(0);
    await until(() => attrValue(c.getSnapshot(), 0x0101, 0x01) === true, 'timer fired', 3000);
    await until(() => c.getSnapshot().timers.length === 0, 'timer removed');
  });

  it('timers can be cancelled; bad arguments are rejected', async () => {
    const c = client();
    c.connect();
    await ready(c);
    await c.req('timer.add', { entity: 0x0101, action: 'on', delay_s: 60 });
    await c.req('timer.cancel', { index: 0 });
    await until(() => c.getSnapshot().timers.length === 0, 'cancelled');
    for (const bad of [
      { entity: 0x0101, action: 'on', delay_s: 0 },
      { entity: 0x0101, action: 'on', delay_s: 1.5 },
      { entity: 0x0101, action: 'blink', delay_s: 5 },
      { entity: 0x0102, action: 'on', delay_s: 5 },
    ]) {
      await expect(c.req('timer.add', bad)).rejects.toMatchObject({ code: 'bad_args' });
    }
    await expect(c.req('timer.add', { entity: 0x9999, action: 'on', delay_s: 5 })).rejects.toMatchObject({ code: 'not_found' });
  });

  it('scenes: put, list for everyone, apply (counts), replace, delete', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const actions = [{ entity: 0x0100, attr: 1, value: false }, { entity: 0x0101, attr: 1, value: true }];
    await c.req('scene.put', { name: 'night', actions });
    await until(() => c.getSnapshot().scenes.length === 1, 'scene listed');
    expect(c.getSnapshot().scenes[0]).toEqual({ name: 'night', actions });

    expect(await c.req('scene.apply', { name: 'night' })).toEqual({ sent: 2, skipped: 0 });
    await until(() => attrValue(c.getSnapshot(), 0x0101, 0x01) === true, 'lamp on');
    expect(attrValue(c.getSnapshot(), 0x0100, 0x01)).toBe(false);

    await c.req('scene.put', { name: 'night', actions: [actions[0]!] }); // same name: replaced
    await until(() => c.getSnapshot().scenes[0]?.actions.length === 1, 'scene replaced');
    expect(c.getSnapshot().scenes).toHaveLength(1);

    hub.setChipStatus(1, 'silent');
    expect(await c.req('scene.apply', { name: 'night' })).toEqual({ sent: 0, skipped: 1 });
    await c.req('scene.del', { name: 'night' });
    await until(() => c.getSnapshot().scenes.length === 0, 'scene deleted');
  });

  it('schedules, timers and rules can apply a scene, and a scene in use cannot be deleted', async () => {
    const c = client();
    c.connect();
    await ready(c);
    await c.req('scene.put', { name: 'night', actions: [{ entity: 0x0101, attr: 1, value: true }] });
    await c.req('schedule.add', { time: '22:00', days: 'weekdays', scene: 'night' });
    await c.req('timer.add', { delay_s: 1, scene: 'night' });
    await c.req('rule.add', { when: { entity: 0x0102, attr: 0x50, op: 'any' }, then: { scene: 'night' } });
    await until(() => c.getSnapshot().schedules.length === 1 && c.getSnapshot().timers.length === 1 && c.getSnapshot().rules.length === 1, 'all listed');
    expect(c.getSnapshot().schedules[0]).toMatchObject({ time: '22:00', days: 'weekdays', scene: 'night' });
    expect(c.getSnapshot().timers[0]).toMatchObject({ scene: 'night' });
    expect(c.getSnapshot().rules[0]!.then).toEqual({ scene: 'night' });

    await expect(c.req('scene.del', { name: 'night' })).rejects.toMatchObject({ code: 'bad_args' });
    await until(() => attrValue(c.getSnapshot(), 0x0101, 0x01) === true, 'the timer applied the scene', 3000);
    await c.req('schedule.del', { index: 0 });
    await c.req('rule.del', { index: 0 });
    await until(() => c.getSnapshot().timers.length === 0, 'timer gone');
    await c.req('scene.del', { name: 'night' }); // nothing uses it any more
  });

  it('a scene target is checked: unknown scene, mixed with a device, or malformed', async () => {
    const c = client();
    c.connect();
    await ready(c);
    await c.req('scene.put', { name: 'night', actions: [{ entity: 0x0101, attr: 1, value: true }] });
    const cases: [string, Record<string, unknown>, string][] = [
      ['schedule.add', { time: '22:00', days: 'daily', scene: 'nope' }, 'not_found'],
      ['schedule.add', { time: '22:00', days: 'daily', scene: 'night', entity: 0x0100 }, 'bad_args'],
      ['schedule.add', { time: '22:00', days: 'daily', scene: 'night', action: 'on' }, 'bad_args'],
      ['schedule.add', { time: '22:00', days: 'daily', scene: 'Bad Name' }, 'bad_args'],
      ['timer.add', { delay_s: 5, scene: 'nope' }, 'not_found'],
      ['timer.add', { delay_s: 5, scene: 'night', entity: 0x0100 }, 'bad_args'],
      ['rule.add', { when: { entity: 0x0102, attr: 0x50, op: 'any' }, then: { scene: 'nope' } }, 'not_found'],
      ['rule.add', { when: { entity: 0x0102, attr: 0x50, op: 'any' }, then: { scene: 'night', entity: 0x0100 } }, 'bad_args'],
    ];
    for (const [op, args, code] of cases) {
      await expect(c.req(op, args)).rejects.toMatchObject({ code });
    }
    expect([hub.schedules.length, hub.timersCount(), hub.rules.length]).toEqual([0, 0, 0]);
  });

  it('scenes: bad input gets specific codes and stores nothing', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const ok = { entity: 0x0100, attr: 1, value: true };
    const cases: [Record<string, unknown>, string][] = [
      [{ actions: [ok] }, 'bad_args'],
      [{ name: 'Bad', actions: [ok] }, 'bad_args'],
      [{ name: 'x', actions: [] }, 'bad_args'],
      [{ name: 'x', actions: [ok, ok] }, 'bad_args'],
      [{ name: 'x', actions: [{ ...ok, value: 5 }] }, 'bad_args'],
      [{ name: 'x', actions: [{ entity: 0x0100, attr: 0x13, value: 5 }] }, 'read_only'],
      [{ name: 'x', actions: [{ ...ok, entity: 0x9999 }] }, 'not_found'],
      [{ name: 'x', actions: [{ ...ok, attr: 99 }] }, 'not_found'],
    ];
    for (const [args, code] of cases) {
      await expect(c.req('scene.put', args)).rejects.toMatchObject({ code });
    }
    await expect(c.req('scene.apply', { name: 'nope' })).rejects.toMatchObject({ code: 'not_found' });
    await expect(c.req('scene.del', { name: 'nope' })).rejects.toMatchObject({ code: 'not_found' });
    expect(hub.scenes).toEqual([]);
  });

  it('wifi.scan lists the networks, strongest first; wifi.set answers at once and the hub then moves (or not)', async () => {
    const c = client({ backoffMs: { min: 20, max: 40 } });
    c.connect();
    await ready(c);
    expect(c.getSnapshot().hub?.wifi).toMatchObject({ ssid: 'home' });
    const res = await c.req('wifi.scan');
    expect((res?.networks as { ssid: string }[]).map((n) => n.ssid)).toEqual(['home', 'cafe', 'neighbour']);

    // An open network that exists: the hub answers, drops the connection while it switches, and the client comes back.
    await c.req('wifi.set', { ssid: 'cafe', password: '' });
    await until(() => hub.wifiRequests.length === 1, 'request seen');
    await until(() => c.getSnapshot().hub?.wifi?.ssid === 'cafe', 'moved to cafe and reconnected', 4000);
    expect(hub.wifiRequests[0]).toMatchObject({ ssid: 'cafe', kept: true });

    // A secured network with the wrong password: the hub could not join, so it stays where it was.
    await c.req('wifi.set', { ssid: 'neighbour', password: 'wrongpass1' });
    await until(() => hub.wifiRequests.length === 2, 'second request');
    await until(() => c.getSnapshot().status === 'ready', 'reconnected', 4000);
    expect(hub.wifiRequests[1]).toMatchObject({ kept: false });
    expect(c.getSnapshot().hub?.wifi?.ssid).toBe('cafe');
  });

  it('wifi.set refuses what the hub would refuse, before touching the network', async () => {
    const c = client();
    c.connect();
    await ready(c);
    for (const bad of [{}, { ssid: 'home' }, { password: '12345678' }, { ssid: '', password: '12345678' }, { ssid: 'home', password: 'short' },
                       { ssid: 's'.repeat(33), password: '' }, { ssid: 5, password: '12345678' }, { ssid: 'home', password: null }]) {
      await expect(c.req('wifi.set', bad)).rejects.toMatchObject({ code: 'bad_args' });
    }
    expect(hub.wifiRequests).toHaveLength(0);
    expect(c.getSnapshot().status).toBe('ready'); // still connected: nothing was dropped
  });

  it('the hub location: set, pushed to every client with today\'s sun, cleared; bad input refused', async () => {
    const a = client();
    const b = client();
    a.connect();
    b.connect();
    await ready(a);
    await ready(b);
    expect(a.getSnapshot().hub?.location).toBeNull();
    await a.req('location.set', { lat: 50.08, lon: 14.43 });
    await until(() => b.getSnapshot().hub?.location?.lat === 50.08, 'b sees the location');
    expect(b.getSnapshot().hub).toMatchObject({ location: { lat: 50.08, lon: 14.43 }, sun: { rise: '06:00', set: '18:00' } });
    const c = client();
    c.connect();
    await ready(c);
    expect(c.getSnapshot().hub?.location).toEqual({ lat: 50.08, lon: 14.43 }); // a newcomer gets it in the welcome
    await a.req('location.clear');
    await until(() => b.getSnapshot().hub?.location === null && b.getSnapshot().hub?.sun === null, 'cleared');
    for (const bad of [{}, { lat: 91, lon: 0 }, { lat: 0, lon: 181 }, { lat: '1', lon: 2 }, { lat: 1 }]) {
      await expect(a.req('location.set', bad)).rejects.toMatchObject({ code: 'bad_args' });
    }
    expect(hub.location).toBeNull();
  });

  it('schedules and rule windows can be relative to the sun', async () => {
    const c = client();
    c.connect();
    await ready(c);
    await c.req('schedule.add', { time: 'sunset+30', days: 'daily', entity: 0x0100, action: 'on' });
    await c.req('rule.add', { when: { entity: 0x0102, attr: 0x50, op: 'any' }, then: { entity: 0x0101, attr: 1, value: true }, between: { from: 'sunset', to: '23:00' } });
    await until(() => c.getSnapshot().schedules.length === 1 && c.getSnapshot().rules.length === 1, 'listed');
    expect(c.getSnapshot().schedules[0]!.time).toBe('sunset+30');
    expect(c.getSnapshot().rules[0]!.between).toEqual({ from: 'sunset', to: '23:00' });
    for (const time of ['sunset+181', 'dusk', 'Sunset']) {
      await expect(c.req('schedule.add', { time, days: 'daily', entity: 0x0100, action: 'on' })).rejects.toMatchObject({ code: 'bad_args' });
    }
    await expect(c.req('rule.add', { when: { entity: 0x0102, attr: 0x50, op: 'any' }, then: { entity: 0x0101, attr: 1, value: true }, between: { from: 'sunset', to: 'sunset' } }))
      .rejects.toMatchObject({ code: 'bad_args' });
  });

  it('an unknown operation is reported as unsupported', async () => {
    const c = client();
    c.connect();
    await ready(c);
    await expect(c.req('reboot')).rejects.toMatchObject({ code: 'unsupported' });
  });
});

describe('a group over the wire', () => {
  it('carries what it is, keeps it through a rename, and lets null clear it', async () => {
    // The same rule the hub follows (core/app_requests.hpp, group_put): silence keeps the
    // icon, null takes it off, and a slug the hub could not hand back is refused.
    const a = client();
    const b = client();
    a.connect();
    b.connect();
    await Promise.all([ready(a), ready(b)]);
    const made = await a.req('group.put', { name: 'Lamps', visible: true, members: [0x0100], icon: 'lamp' });
    const id = (made as { index: number }).index;
    const iconAt = (c: HubClient) => c.getSnapshot().groups.find((g) => g.id === id)?.icon ?? null;
    await until(() => iconAt(b) === 'lamp', 'the icon reaches the other client');

    await a.req('group.put', { id, name: 'Lights', visible: true, members: [0x0100] });
    await until(() => b.getSnapshot().groups.find((g) => g.id === id)?.name === 'Lights', 'renamed');
    expect(iconAt(b)).toBe('lamp');

    await a.req('group.put', { id, name: 'Lights', visible: true, members: [0x0100], icon: null });
    await until(() => iconAt(b) === null, 'the icon is cleared');

    for (const icon of ['Lamp', 'tea kettle', 'washing-machine-x', '-lamp']) {
      await expect(a.req('group.put', { id, name: 'Lights', visible: true, members: [0x0100], icon }))
        .rejects.toMatchObject({ code: 'bad_args' });
    }
    await a.req('group.del', { id });
  });

  it("gives a remote's key a group that already exists", async () => {
    // The key stores the group's id; the hub has to take `group` where a device would go.
    const remote = 0x0110;
    hub.simulateJoin(remote, 'remote1', 'button');
    const a = client();
    a.connect();
    await ready(a);
    hub.press(remote, 5);  // the hub only knows a remote's keys once it has heard one
    await until(() => a.getSnapshot().buttons.some((b) => b.entity === remote), 'the remote is known');
    const made = await a.req('group.put', { name: 'Lamps', visible: true, members: [0x0100, 0x0101] });
    const id = (made as { index: number }).index;
    await a.req('button.set', { entity: remote, gesture: 'double', op: 'toggle', group: id });
    await until(
      () => a.getSnapshot().buttons.some((b) => b.entity === remote &&
        b.gestures.some((g) => g.gesture === 'double' && g.group === id)),
      'the key switches the group');
    await expect(a.req('button.set', { entity: remote, gesture: 'double', op: 'toggle', group: 250 }))
      .rejects.toMatchObject({ code: 'not_found' });
    await a.req('button.clear', { entity: remote, gesture: 'double' });
    await a.req('group.del', { id });
  });
});

describe('a connection that went silent', () => {
  it('is dropped and re-made when nothing arrives for staleAfterMs, though the socket never closed', async () => {
    let freeze = false;
    let made = 0;
    const freezing = (url: string): SocketLike => {
      made++;
      const ws = new NodeWebSocket(url) as unknown as SocketLike;
      const wrapped: SocketLike = {
        onopen: null, onmessage: null, onclose: null, onerror: null,
        send: (d) => ws.send(d),
        close: () => ws.close(),
      };
      ws.onopen = (e) => wrapped.onopen?.(e);
      ws.onmessage = (e) => { if (!freeze) wrapped.onmessage?.(e); };   // the link "dies": data stops, no close
      ws.onclose = (e) => { if (!freeze) wrapped.onclose?.(e); };
      ws.onerror = (e) => wrapped.onerror?.(e);
      return wrapped;
    };
    const c = client({ socketFactory: freezing, staleAfterMs: 300, backoffMs: { min: 20, max: 40 } });
    c.connect();
    await ready(c);
    expect(made).toBe(1);
    freeze = true;
    await until(() => made === 2, 'a second socket was opened', 3000);
    freeze = false;
    await ready(c); // and the new connection works: a fresh welcome and snapshot
    expect(c.getSnapshot().entities.length).toBeGreaterThan(0);
  });

  it('a healthy connection that keeps hearing from the hub is left alone; 0 turns the watch off', async () => {
    const made: number[] = [];
    const counting = (url: string): SocketLike => { made.push(1); return wsFactory(url); };
    const a = client({ socketFactory: counting, staleAfterMs: 400 });
    a.connect();
    await ready(a);
    for (let i = 0; i < 6; i++) {            // 6 × 150 ms of live traffic, longer than staleAfterMs
      hub.setValue(0x0100, 0x13, 10 + i);
      await new Promise((r) => setTimeout(r, 150));
    }
    expect(made).toHaveLength(1);

    let frozen = false;
    const mute = (url: string): SocketLike => {
      const ws = new NodeWebSocket(url) as unknown as SocketLike;
      const w: SocketLike = { onopen: null, onmessage: null, onclose: null, onerror: null, send: (d) => ws.send(d), close: () => ws.close() };
      ws.onopen = (e) => w.onopen?.(e);
      ws.onmessage = (e) => { if (!frozen) w.onmessage?.(e); };
      ws.onclose = (e) => w.onclose?.(e);
      return w;
    };
    const b = client({ socketFactory: (u) => { made.push(2); return mute(u); }, staleAfterMs: 0 });
    b.connect();
    await ready(b);
    frozen = true;
    await new Promise((r) => setTimeout(r, 700));
    expect(made.filter((x) => x === 2)).toHaveLength(1); // never replaced
  });
});

describe('reconnecting', () => {
  it('after the connection drops the client reconnects and gets a fresh snapshot', async () => {
    const c = client();
    c.connect();
    await ready(c);
    const states: HomeState['status'][] = [];
    c.subscribe(() => states.push(c.getSnapshot().status));
    hub.setValue(0x0100, 0x13, 99);
    await until(() => attrValue(c.getSnapshot(), 0x0100, 0x13) === 99, 'before drop');
    hub.dropAll();
    await until(() => c.getSnapshot().status === 'reconnecting', 'reconnecting');
    // The link is gone, but what we knew stays on screen — marked as not live.
    expect(c.getSnapshot().entities).not.toEqual([]);
    expect(attrValue(c.getSnapshot(), 0x0100, 0x13)).toBe(99);
    expect(c.getSnapshot().stale).toBe(true);
    expect(c.getSnapshot().savedAt).not.toBeNull();
    await ready(c);
    expect(attrValue(c.getSnapshot(), 0x0100, 0x13)).toBe(99); // the hub's current value
    expect(c.getSnapshot().stale).toBe(false); // live again
    expect(c.getSnapshot().savedAt).toBeNull();
    expect(states).toContain('reconnecting');
  });

  it('requests in flight when the connection drops are rejected, not left hanging', async () => {
    const c = client();
    c.connect();
    await ready(c);
    hub.opts.ackDelayMs = 10_000;
    const p = c.cmd(0x0101, 0x01, true);
    const rejected = expect(p).rejects.toMatchObject({ code: 'disconnected' });
    await new Promise((r) => setTimeout(r, 50));
    hub.dropAll();
    await rejected;
  });

  it('keeps retrying while the hub is down and recovers when it is back', async () => {
    const port = hub.port;
    const priv = hub.channelPriv;
    const c = client({ url: `ws://127.0.0.1:${port}/ws` });
    c.connect();
    await ready(c);
    await hub.close();
    await until(() => c.getSnapshot().status === 'reconnecting', 'reconnecting');
    await new Promise((r) => setTimeout(r, 200)); // several failed attempts
    // The same channel key: a real hub keeps it across a reboot, and a phone
    // that found a different one would be right to refuse.
    hub = await MockHub.start({ port, helloTimeoutMs: 300, ackDelayMs: 10, channelPriv: priv });
    await ready(c);
  });

  it('close() stops everything for good', async () => {
    const c = client();
    c.connect();
    await ready(c);
    c.close();
    expect(c.getSnapshot().status).toBe('closed');
    await until(() => hub.clientCount === 0, 'hub sees the disconnect');
    await new Promise((r) => setTimeout(r, 150));
    expect(c.getSnapshot().status).toBe('closed');
    expect(hub.clientCount).toBe(0);
    await expect(c.cmd(0x0100, 0x01, true)).rejects.toBeInstanceOf(HubError);
  });

  it('connect() after close() starts a closed client again (effects re-run in React)', async () => {
    const c = client();
    c.connect();
    await ready(c);
    c.close();
    expect(c.getSnapshot().status).toBe('closed');
    c.connect();
    await ready(c);
    expect(c.getSnapshot().entities).toHaveLength(defaultEntities().length);
  });

  it('reconnect: false leaves it disconnected after a drop', async () => {
    const c = client({ reconnect: false });
    c.connect();
    await ready(c);
    hub.dropAll();
    await until(() => c.getSnapshot().status === 'reconnecting', 'dropped');
    await new Promise((r) => setTimeout(r, 200));
    expect(hub.clientCount).toBe(0);
  });
});

describe('history', () => {
  type Page = { now: number; latest: number; oldest: number; more: boolean; events: { seq: number; age: number; kind: string; what?: string; entity?: number; attr?: number; value?: unknown }[] };
  const hist = async (c: HubClient, args?: Record<string, unknown>) => (await c.req('history', args)) as unknown as Page;

  it('starts with the hub starting, then records commands and the changes they cause, newest first', async () => {
    const c = client();
    c.connect();
    await ready(c);
    let p = await hist(c);
    expect(p.events.map((e) => e.kind)).toEqual(['boot']);
    expect(p.events[0]).toMatchObject({ seq: 1, what: 'power_on' });
    expect(p.now).toBeGreaterThan(1_700_000_000);

    await c.cmd(0x0101, 0x01, true); // lamp on
    p = await hist(c);
    expect(p.events.map((e) => e.kind)).toEqual(['state', 'command', 'boot']);
    expect(p.events[0]).toMatchObject({ entity: 0x0101, attr: 1, value: true });
    expect(p.events[1]).toMatchObject({ entity: 0x0101, attr: 1, value: true });
    expect(p.latest).toBe(3);
    expect(p.oldest).toBe(1);
  });

  it('a device changing by itself is recorded, the noisy measurements are not', async () => {
    const c = client();
    c.connect();
    await ready(c);
    hub.setValue(0x0102, 0x50, true); // motion
    hub.setValue(0x0100, 0x13, 77); // power
    hub.setValue(0x0100, 0x14, 9); // energy
    const p = await hist(c);
    expect(p.events.map((e) => e.kind)).toEqual(['state', 'boot']);
    expect(p.events[0]).toMatchObject({ entity: 0x0102, attr: 0x50, value: true });
  });

  it('a command that fails is recorded as failed, with why', async () => {
    hub.forceAck = 'unreachable';
    const c = client();
    c.connect();
    await ready(c);
    await c.cmd(0x0101, 0x01, true);
    const p = await hist(c);
    expect(p.events.map((e) => e.kind)).toEqual(['command_failed', 'command', 'boot']);
    expect(p.events[0]).toMatchObject({ what: 'unreachable', entity: 0x0101 });
  });

  it('chips going quiet and coming back, and timers that ran, are in it', async () => {
    const c = client();
    c.connect();
    await ready(c);
    hub.setChipStatus(1, 'silent');
    hub.setChipStatus(1, 'ready');
    const t = await c.req('timer.add', { entity: 0x0100, action: 'off', delay_s: 1 });
    expect(t.index).toBe(0);
    await until(() => hub.timersCount() === 0, 'timer fired', 3000);
    const p = await hist(c);
    expect(p.events.map((e) => `${e.kind}${e.what ? ':' + e.what : ''}`)).toEqual(['state', 'timer', 'chip:resumed', 'chip:lost', 'boot:power_on']);
  });

  it('pages back with `before`, and `limit` caps a page', async () => {
    const c = client();
    c.connect();
    await ready(c);
    for (let i = 0; i < 6; i++) hub.setValue(0x0102, 0x50, i % 2 === 0);
    const first = await hist(c, { limit: 4 });
    expect(first.events.map((e) => e.seq)).toEqual([7, 6, 5, 4]);
    expect(first.more).toBe(true);
    const second = await hist(c, { limit: 4, before: 4 });
    expect(second.events.map((e) => e.seq)).toEqual([3, 2, 1]);
    expect(second.more).toBe(false);
    expect((await hist(c, { limit: 3, before: 4 })).more).toBe(false); // exactly the rest: nothing beyond
    expect((await hist(c, { before: 1 })).events).toEqual([]);
  });

  it('only one device: its changes and commands, not the others', async () => {
    const c = client();
    c.connect();
    await ready(c);
    await c.cmd(0x0101, 0x01, true);
    hub.setValue(0x0102, 0x50, true);
    hub.setChipStatus(1, 'silent');
    const p = await hist(c, { entity: 0x0101 });
    expect(p.events.map((e) => e.kind)).toEqual(['state', 'command']);
    expect(p.more).toBe(false); // the ring has older events, but none about this device
    expect((await hist(c, { entity: 0x0777 })).events).toEqual([]);
  });

  it('refuses arguments the hub would refuse', async () => {
    const c = client();
    c.connect();
    await ready(c);
    for (const bad of [{ limit: 0 }, { limit: 25 }, { limit: '5' }, { before: -1 }, { entity: 70000 }, { entity: 'x' }]) {
      await expect(c.req('history', bad)).rejects.toMatchObject({ code: 'bad_args' });
    }
  });

  it('holds the last 256 events; older ones are overwritten and `oldest` moves', async () => {
    const c = client();
    c.connect();
    await ready(c);
    for (let i = 0; i < 300; i++) hub.setValue(0x0102, 0x50, i % 2 === 0);
    const p = await hist(c);
    expect(p.latest).toBe(301);
    expect(p.oldest).toBe(46);
    expect(p.events).toHaveLength(24);
  });
});

describe('the cached state', () => {
  const cached = {
    ...initialState,
    stale: true,
    savedAt: 1700000000000,
    entities: [
      {
        id: 0x0100,
        name: 'plug1',
        room: 'Kitchen',
        chip: 1,
        device: 'switch',
        attrs: [{ id: 0x01, name: 'on_off', vt: 'bool' as const, flags: ['r' as const, 'w' as const], value: true }],
      },
    ],
  };

  it('shows what the app knows until the hub says otherwise', () => {
    const c = client();
    c.hydrate(cached);
    expect(c.getSnapshot().entities.map((e) => e.name)).toEqual(['plug1']);
    // The room the hub assigned survives the cache: a stale app still shows the home as it was.
    expect(c.getSnapshot().entities.map((e) => e.room)).toEqual(['Kitchen']);
    expect(c.getSnapshot().stale).toBe(true);
    expect(c.getSnapshot().savedAt).toBe(1700000000000);
  });

  it('the hub\'s snapshot replaces the cache, and the state is live again', async () => {
    const c = client();
    c.hydrate(cached);
    c.connect();
    await ready(c);
    expect(c.getSnapshot().entities.map((e) => e.name)).toEqual(['plug1', 'lamp', null, 'Climate']);
    expect(c.getSnapshot().stale).toBe(false);
    expect(c.getSnapshot().savedAt).toBeNull();
  });

  it('a cache that arrives after the hub spoke is ignored', async () => {
    const c = client();
    c.connect();
    await ready(c);
    c.hydrate(cached);
    expect(c.getSnapshot().entities).toHaveLength(defaultEntities().length);
    expect(c.getSnapshot().stale).toBe(false);
  });

  it('a handed-over connection says so', () => {
    const c = client();
    expect(c.isHandedOver).toBe(false);
    c.handOver();
    expect(c.isHandedOver).toBe(true);
  });
});

describe('a remote bound straight to a group', () => {
  it('binds, is reported as a group binding, and goes again', async () => {
    const a = client();
    a.connect();
    await ready(a);
    const remote = 0x0111;
    hub.simulateJoin(remote, 'remote2', 'button');
    hub.press(remote, 5);
    await until(() => a.getSnapshot().buttons.some((b) => b.entity === remote), 'the remote is known');
    const made = await a.req('group.put', { name: 'Lamps', visible: true, members: [0x0100, 0x0101] });
    const id = (made as { index: number }).index;

    await a.req('button.bind', { entity: remote, group: id });
    await until(() => a.getSnapshot().buttons.find((b) => b.entity === remote)?.bound_group === id,
      'bound to the group');
    // bound_to stays null: the group is no device, and a client that does not know about
    // group bindings must not go looking for one.
    expect(a.getSnapshot().buttons.find((b) => b.entity === remote)?.bound_to).toBeNull();
    // The group may not be deleted while a key is bound to it: ids are handed out again.
    await expect(a.req('group.del', { id })).rejects.toMatchObject({ code: 'bad_args' });

    await a.req('button.unbind', { entity: remote });
    await until(() => a.getSnapshot().buttons.find((b) => b.entity === remote)?.bound_group === null,
      'loose again');
    await a.req('group.del', { id });
  });
});


describe('the hello deadline', () => {
  it('starts when the handshake is over, not when the socket opens', async () => {
    // The hub spends its own time on the handshake — ~700 ms of X25519 on the
    // chip, serialised with whoever else is arriving. Charging that to the
    // client's deadline makes the hub drop people for being slow when the hub
    // was the slow one, and the slower the chip the more it does it.
    const slow = await MockHub.start({ helloTimeoutMs: 200, handshakeDelayMs: 400 });
    const c = new HubClient({
      url: slow.url,
      token: slow.token,
      hubKey: slow.channelPub,
      deviceKey: testDeviceKey,
      socketFactory: wsFactory,
      backoffMs: { min: 20, max: 60 },
      requestTimeoutMs: 2000,
    });
    try {
      c.connect();
      await until(() => c.getSnapshot().status === 'ready', 'status ready', 4000);
    } finally {
      c.close();
      await slow.close();
    }
  });
});
