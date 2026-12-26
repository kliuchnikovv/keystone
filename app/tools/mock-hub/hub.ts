// A software stand-in for the hub that speaks docs/app-protocol.md, so the client
// library and the app can be developed and tested without hardware. It mirrors the
// real hub's rules where the protocol states them (handshake timeout, 3 clients,
// failed-auth lockout, validation, re-broadcast after mutations).
import { createServer as createHttpsServer, type Server as HttpsServer } from 'node:https';
import { WebSocketServer, type WebSocket, type RawData } from 'ws';
import { x25519 } from '@noble/curves/ed25519.js';
import { NoiseSession } from '../../src/protocol/noise';
import { fingerprint, fromHex, toHex } from '../../src/devicekeycore';
import {
  MAX_FRAME_BYTES,
  PROTOCOL_VERSION,
  type Action,
  type AckStatus,
  type Attr,
  type Chip,
  type Days,
  type DeviceOtaPhase,
  type AllowedDevice,
  type Entity,
  type ErrorCode,
  type HistoryEvent,
  type HubInfo,
  type MatterCode,
  type MatterState,
  type WifiNetwork,
  type Rule,
  type Group,
  type Scene,
  type Schedule,
  type ServerMessage,
  type Timer,
  type Value,
  type Button,
  type ButtonGesture,
  type ButtonOp,
  type GestureName,
} from '../../src/protocol/messages';

import { gestureOfEvent } from '../../src/model/buttons';
import { nameProblem } from '../../src/model/names';

const GESTURE_NAMES: GestureName[] = ['on', 'off', 'press', 'up', 'down', 'hold', 'double', 'triple'];
const BUTTON_OPS: ButtonOp[] = ['none', 'set', 'toggle', 'dim_up', 'dim_down', 'scene'];

export const MAX_CLIENTS = 3;
const MAX_RULES = 16;
const MAX_SCHEDULES = 8;
const MAX_TIMERS = 8;
const AUTH_FAILURES_BEFORE_LOCKOUT = 5;
const RING_SIZE = 256; // the real hub's event ring
const HISTORY_PAGE = 24;

export interface MockHubOptions {
  /** 0 = pick a free port. */
  port?: number;
  token?: string;
  helloTimeoutMs?: number;
  /**
   * The hub's Noise channel key. A real hub keeps this in NVS and so has the
   * same one after a reboot; pass it to a restarted mock for the same effect.
   * Without it a restart is, as far as a phone can tell, a different hub —
   * which is the right answer, and why this has to be said explicitly.
   */
  channelPriv?: Uint8Array;
  /**
   * Delay before the hub answers the Noise handshake. A real hub spends real
   * time here (~700 ms of X25519 on the chip, serialised with other clients),
   * and this lets a test say so.
   */
  handshakeDelayMs?: number;
  /** Delay before the chip's ACK follows `accepted`. */
  ackDelayMs?: number;
  lockoutMs?: number;
  /** Push new events as they happen (the real hub does); false behaves like a hub from before live history. */
  pushHistory?: boolean;
  name?: string;
  /** Entities per snapshot frame (0 = everything in one frame), to exercise parts. */
  snapshotChunk?: number;
  /** Serve wss:// with this identity (PEM strings) instead of plain ws://. */
  tls?: { key: string; cert: string } | null;
  /** The real hub sends something at least every 10 s (chip telemetry); the mock sends a `time` event this often (0 = never). */
  heartbeatMs?: number;
  /**
   * The first-time setup code (12 characters, as the real hub's label has it). A client that signs in with it is a setup
   * client: no snapshot, no events, only `wifi.scan` and `setup.apply`. null = this hub has no setup mode.
   */
  setupCode?: string | null;
}

/** An event as the mock keeps it: the wire event with an absolute time instead of an age. */
type MockEvent = Omit<HistoryEvent, 'age'> & { at: number };

interface TimerEntry {
  entity: number;
  attr: number;
  action: Action;
  scene?: string;
  dueAt: number;
  handle: ReturnType<typeof setTimeout>;
}

interface ClientInfo {
  ws: WebSocket;
  ip: string;
  authed: boolean;
  /** Signed in with the setup code. */
  setupOnly: boolean;
  helloTimer: ReturnType<typeof setTimeout>;
  /** The sealed channel, once this client starts the handshake. */
  noise?: NoiseSession;
  /** Whose device key opened it, in hex: what revoking matches against. */
  deviceKey?: string;
  /**
   * Waiting to be let in: a sealed channel and the welcome that says so, and
   * nothing else. It does not count towards the client limit — a stranger
   * knocking must not lock out the person holding an allowed phone.
   */
  pending: boolean;
}

const DEVICE_FIRST_ENTITY = 0x0100;

function attr(id: number, name: string, vt: Attr['vt'], flags: Attr['flags'], value: Value): Attr {
  return { id, name, vt, flags, value };
}

export function defaultEntities(): Entity[] {
  return [
    {
      id: DEVICE_FIRST_ENTITY,
      name: 'plug1',
      room: null,
      icon: null,
      chip: 1,
      device: 'switch',
      attrs: [
        attr(0x01, 'on_off', 'bool', ['r', 'w', 'rep'], true),
        attr(0x13, 'power_w', 'u16', ['r', 'rep'], 3),
        attr(0x14, 'energy_wh', 'u32', ['r', 'rep'], 1280),
      ],
    },
    {
      id: DEVICE_FIRST_ENTITY + 1,
      name: 'lamp',
      room: null,
      icon: null,
      chip: 1,
      device: 'light',
      attrs: [
        attr(0x01, 'on_off', 'bool', ['r', 'w', 'rep'], false),
        attr(0x02, 'brightness', 'u8', ['r', 'w', 'rep'], 128),
      ],
    },
    {
      id: DEVICE_FIRST_ENTITY + 2,
      name: null,
      room: null,
      icon: null,
      chip: 1,
      device: 'occupancy',
      attrs: [attr(0x50, 'occupied', 'bool', ['r', 'rep'], false)],
    },
    {
      id: DEVICE_FIRST_ENTITY + 3,
      name: 'Climate',
      room: 'Bedroom',
      icon: null,
      chip: 1,
      device: 'sensor',
      attrs: [
        attr(0x10, 'temperature', 'i16', ['r', 'rep'], 234),
        attr(0x11, 'humidity', 'u16', ['r', 'rep'], 580),
        attr(0x1f, 'battery', 'u8', ['r', 'rep'], 72),
      ],
    },
  ];
}

export function defaultChips(): Chip[] {
  return [
    {
      id: 1,
      label: 'zigbee',
      status: 'ready',
      boot_id: 129,
      reboots: 0,
      telemetry: { heap: 377260, uptime_s: 4480, tx_frames: 1880, crc_errors: 0 },
    },
    {
      id: 2,
      label: 'thread',
      status: 'ready',
      boot_id: 32,
      reboots: 0,
      telemetry: { heap: 237124, uptime_s: 4350, tx_frames: 1757, crc_errors: 0 },
    },
  ];
}

export class MockHub {
  readonly token: string;
  entities: Entity[] = defaultEntities();
  chips: Chip[] = defaultChips();
  rules: Rule[] = [];
  schedules: Schedule[] = [];
  scenes: Scene[] = [];
  groups: Group[] = [];
  private nextGroupId = 1;
  buttons: Button[] = [];
  /** The phones that reported their presence, by name. */
  phones: { name: string; entity: number; home: boolean }[] = [];
  private timers: TimerEntry[] = [];
  private events: MockEvent[] = [];
  private eventSeq = 1;
  private pushedSeq = 0;
  private pushTimer: ReturnType<typeof setTimeout> | null = null;
  private clients = new Set<ClientInfo>();
  private failures = new Map<string, { count: number; until: number }>();
  private wss: WebSocketServer;
  private https: HttpsServer | null = null;
  private seq = 1;
  /** How many `hello` frames the hub has received (a pinned client must send none to a wrong server). */
  helloCount = 0;
  /**
   * The hub's Noise channel key. A real hub makes this once and keeps it in
   * NVS; the mock makes a fresh one per run, which is right for a test — a
   * client that assumes it knows the key without asking should fail.
   */
  readonly channelPriv: Uint8Array;
  readonly channelPub: Uint8Array;
  /** The devices allowed on the sealed channel, by public key (hex). */
  readonly allowedDeviceKeys = new Set<string>();
  /**
   * Whether this hub has ever had a device. A hub that never has cannot have
   * anybody inside to approve a newcomer, so a knock there would be a dead
   * end; the first phone is enrolled by the console or by setup.
   */
  everEnrolled = false;
  /** The one phone waiting to be let in: its key, and what it calls itself. */
  pending: { key: string; kind: 'phone' | 'browser' } | null = null;
  /**
   * Who is allowed in, as the snapshot shows it. The key is kept beside each row
   * because revoking closes that device's sockets, which the real hub does from
   * the key; it is never put on the wire.
   */
  readonly allowedDevices: (AllowedDevice & { key: string })[] = [];
  readonly opts: Required<MockHubOptions>;
  private heartbeat: ReturnType<typeof setInterval> | null = null;
  /** When set, every command is answered with this ACK status (and changes nothing unless 'ok'). */
  forceAck: AckStatus | null = null;
  /** The running update, if any: the mock pretends to make progress. */
  ota: { state: string; pct: number; chip: number; message: string } | null = null;
  /** The relay the hub would talk to, if one is set up. */
  relayUrl: string | null = null;
  /** What the app asked the hub to do to itself. */
  rebootCalls = 0;
  factoryResetCalls = 0;
  wifiForgetCalls = 0;

  private constructor(wss: WebSocketServer, opts: Required<MockHubOptions>) {
    this.wss = wss;
    this.opts = opts;
    this.token = opts.token;
    this.channelPriv = opts.channelPriv;
    this.channelPub = x25519.getPublicKey(this.channelPriv);
    this.record({ kind: 'boot', what: 'power_on' });
    wss.on('connection', (ws, req) => this.onConnection(ws, req.socket.remoteAddress ?? '?'));
    if (opts.heartbeatMs > 0) {
      this.heartbeat = setInterval(() => this.broadcast({ type: 'time', time: Math.floor(Date.now() / 1000), tz: 'UTC', synced: true }), opts.heartbeatMs);
      this.heartbeat.unref();
    }
  }

  static async start(options: MockHubOptions = {}): Promise<MockHub> {
    const opts: Required<MockHubOptions> = {
      port: 0,
      token: 'test-token',
      channelPriv: freshSecret(),
      helloTimeoutMs: 5000,
      handshakeDelayMs: 0,
      ackDelayMs: 20,
      lockoutMs: 60_000,
      pushHistory: true,
      name: 'mock-home',
      snapshotChunk: 0,
      tls: null,
      heartbeatMs: 10_000,
      setupCode: null,
      ...options,
    };
    if (opts.tls) {
      const https = createHttpsServer({ key: opts.tls.key, cert: opts.tls.cert });
      const wss = new WebSocketServer({ server: https, maxPayload: MAX_FRAME_BYTES });
      await new Promise<void>((resolve) => https.listen(opts.port, '127.0.0.1', () => resolve()));
      const hub = new MockHub(wss, opts);
      hub.https = https;
      return hub;
    }
    const wss = new WebSocketServer({ port: opts.port, host: '127.0.0.1', maxPayload: MAX_FRAME_BYTES });
    await new Promise<void>((resolve) => wss.once('listening', () => resolve()));
    return new MockHub(wss, opts);
  }

  get port(): number {
    const a = (this.https ?? this.wss).address();
    return typeof a === 'object' && a ? a.port : 0;
  }
  get url(): string {
    return `${this.https ? 'wss' : 'ws'}://127.0.0.1:${this.port}/ws`;
  }
  /** Push the whole picture again, as the hub does when its structure changes. */
  resendSnapshot(): void {
    for (const c of this.clients) if (c.authed && !c.setupOnly && !c.pending) this.sendSnapshot(c.ws);
  }

  get clientCount(): number {
    // A phone that is only asking is not a client of the home, and must not
    // count against the limit — as the firmware counts it.
    return [...this.clients].filter((c) => c.authed && !c.pending).length;
  }

  async close(): Promise<void> {
    if (this.heartbeat) clearInterval(this.heartbeat);
    if (this.pushTimer) clearTimeout(this.pushTimer);
    for (const t of this.timers) clearTimeout(t.handle);
    this.timers = [];
    for (const c of this.clients) {
      clearTimeout(c.helloTimer);
      c.ws.terminate();
    }
    await new Promise<void>((resolve) => this.wss.close(() => resolve()));
    if (this.https) {
      this.https.closeAllConnections();
      await new Promise<void>((resolve) => this.https!.close(() => resolve()));
    }
  }

  /** What the app asked for with pair / identify / unpair (for tests). */
  readonly pairCalls: number[] = [];
  readonly scenesApplied: string[] = [];
  readonly identifyCalls: number[] = [];
  readonly unpairCalls: number[] = [];
  readonly deviceOtaCalls: number[] = [];
  private deviceOtaRunning = false;
  readonly matterCalls: { kind: number; payload: string }[] = [];
  /** How many times `matter.commission.cancel` arrived. */
  matterCancelCalls = 0;
  matter: { state: MatterState; code: MatterCode; entity: number; message: string } | null = null;
  /** The open commissioning window, when there is one. */
  share: { code: string; qr: string; expires_at: number } | null = null;

  simulateMatter(state: MatterState, code: MatterCode = 'ok', entity = 0, message = ''): void {
    this.matter = { state, code, entity, message };
    this.broadcast({ type: 'matter', state, code, entity, message });
  }

  /** A device joining while the network is open: it appears in every client's list.
   *  `kind` 'button' makes it a remote, which is what the setup screen is driven with. */
  simulateJoin(id: number, name: string | null = null, kind: 'switch' | 'button' = 'switch'): void {
    this.entities.push(
      kind === 'button'
        ? { id, name, room: null, icon: null, chip: 1, device: 'button', attrs: [attr(0x60, 'event', 'enum8', ['r', 'rep'], 0)] }
        : { id, name, room: null, icon: null, chip: 1, device: 'switch', attrs: [attr(0x01, 'on_off', 'bool', ['r', 'w', 'rep'], false)] },
    );
    this.resync();
  }

  /** How many timers are pending (for tests). */
  timersCount(): number {
    return this.timers.length;
  }

  /** Drop every connection without a goodbye (to test reconnects). */
  dropAll(): void {
    for (const c of this.clients) c.ws.terminate();
  }

  // ---- simulated device-side changes ------------------------------------------

  /** Put an event in the history ring, as the hub's producers do. */
  private record(e: Omit<HistoryEvent, 'seq' | 'age'>): void {
    this.events.push({ ...e, seq: this.eventSeq++, at: Date.now() });
    if (this.events.length > RING_SIZE) this.events.shift();
    if (this.opts.pushHistory && this.pushTimer === null) this.pushTimer = setTimeout(() => this.pushHistory(), 5);
  }

  /** What the real hub's main loop does every 250 ms: the events nobody has been told about go out in one message. */
  private pushHistory(): void {
    this.pushTimer = null;
    const fresh = this.events.filter((e) => e.seq > this.pushedSeq).slice(-HISTORY_PAGE);
    const latest = this.events[this.events.length - 1]?.seq ?? 0;
    this.pushedSeq = latest;
    if (fresh.length === 0) return;
    const now = Date.now();
    this.broadcast({
      type: 'history',
      now: Math.floor(now / 1000),
      latest,
      events: fresh.reverse().map(({ at, ...e }): HistoryEvent => ({ ...e, age: Math.max(0, Math.round((now - at) / 1000)) })),
    });
  }

  /** A device reports a new value (as if a STATE arrived from a chip). */
  /** Act out a press: the code, then 0 again, exactly as a real remote's pulse arrives.
   *  For driving the setup screen by hand, with no remote on the desk. */
  press(entity: number, code: number, pulseMs = 400): void {
    this.setValue(entity, 0x60, code);
    const b = this.remote(entity);
    if (b !== null) {
      const g = gestureOfEvent(code);
      if (g !== null && !b.seen.includes(g)) {
        b.seen = [...b.seen, g];
        this.resync();
      }
    }
    setTimeout(() => this.setValue(entity, 0x60, 0), pulseMs);
  }

  setValue(entity: number, attrId: number, value: Value): void {
    const a = this.attrOf(entity, attrId);
    if (!a || a.value === value) return;
    a.value = value;
    // Not the noisy measurements (power, energy, light level), and not a button's return to idle.
    if (![0x12, 0x13, 0x14].includes(attrId) && !(a.name === 'event' && value === 0)) {
      this.record({ kind: 'state', entity, attr: attrId, value });
    }
    this.broadcast({ type: 'state', entity, attr: attrId, value });
  }

  setChipStatus(id: number, status: Chip['status']): void {
    const c = this.chips.find((x) => x.id === id);
    if (!c) return;
    if (status !== c.status && (status === 'silent' || c.status === 'silent')) {
      this.record({ kind: 'chip', what: status === 'silent' ? 'lost' : 'resumed', ref: c.id, value: 20 });
    }
    c.status = status;
    this.broadcast({ type: 'chip', id: c.id, status: c.status, boot_id: c.boot_id, reboots: c.reboots, telemetry: c.telemetry });
  }

  // ---- connection handling ----------------------------------------------------

  private onConnection(ws: WebSocket, ip: string): void {
    const ban = this.failures.get(ip);
    if (ban && ban.count >= AUTH_FAILURES_BEFORE_LOCKOUT && Date.now() < ban.until) {
      this.sendTo(ws, { type: 'error', code: 'unauthorized', message: 'locked out' });
      ws.close();
      return;
    }
    const client: ClientInfo = {
      ws,
      ip,
      authed: false,
      pending: false,
      setupOnly: false,
      helloTimer: setTimeout(() => {
        this.sendTo(ws, { type: 'error', code: 'unauthorized', message: 'hello timeout' });
        ws.close();
      }, this.opts.helloTimeoutMs),
    };
    this.clients.add(client);
    ws.on('message', (data: RawData, isBinary: boolean) => this.onFrame(client, data, isBinary));
    ws.on('close', () => {
      clearTimeout(client.helloTimer);
      this.clients.delete(client);
    });
    ws.on('error', () => ws.terminate());
  }

  private onFrame(c: ClientInfo, data: RawData, isBinary: boolean): void {
    if (isBinary) {
      const bytes = toBytes(data);
      if (c.noise === undefined) {
        // The hub is about to spend its own time on X25519. Nothing the client
        // does can hurry that, so its deadline does not run while it waits.
        clearTimeout(c.helloTimer);
        // The first binary frame is message 1 of the handshake.
        const session = NoiseSession.forResponder(this.channelPriv);
        let peerStatic: Uint8Array;
        try {
          ({ peerStatic } = session.readMessage1(bytes));
        } catch {
          return this.fail(c, 'unauthorized');
        }
        // A handshake that completes proves the caller holds a key, never
        // that this home accepts it.
        //
        // This mock stands in for the hub where there is no board to test
        // against, so it must not be laxer than the firmware in the places the
        // firmware is strict. It used to let ANY key in for as long as its list
        // was empty — and that is what hid, until a reviewer read the firmware,
        // that nothing in the app ever put a first device on the hub's list.
        //
        // A hub with no devices now learns the first one that handshakes, the
        // way a real hub learns the phone that sets it up, and from then on it
        // is as fussy as the firmware: the SECOND, different key waits to be
        // let in. So a test needs no boilerplate to get its own phone in, and
        // no test can quietly rely on a hub that admits strangers.
        const hex = Array.from(peerStatic, (b) => b.toString(16).padStart(2, '0')).join('');
        if (this.allowedDeviceKeys.size === 0 && !this.everEnrolled) {
          this.allowedDeviceKeys.add(hex);
          this.allowedDevices.push({
            name: 'this phone', fingerprint: fingerprint(peerStatic), kind: 'phone',
            last_seen: Math.floor(Date.now() / 1000), key: hex,
          });
          this.everEnrolled = true;
        }
        if (!this.allowedDeviceKeys.has(hex)) {
          // Not on the list. If this home has somebody inside to ask, the
          // handshake still completes and the phone waits; if it does not,
          // there is nobody to say yes and the request would hang forever.
          if (!this.everEnrolled) return this.fail(c, 'unauthorized');
          c.pending = true;
          this.pending = { key: hex, kind: 'phone' };
        }
        c.noise = session;
        c.deviceKey = hex;
        const answer = (): void => {
          // The clock on `hello` restarts here: the time since msg1 arrived was
          // the hub's own crypto, and a client must not be dropped for it.
          this.armHello(c);
          c.ws.send(session.writeMessage2());
        };
        if (this.opts.handshakeDelayMs > 0) setTimeout(answer, this.opts.handshakeDelayMs);
        else answer();
        return;
      }
      let plain: Uint8Array;
      try {
        plain = c.noise.open(bytes);
      } catch {
        return this.fail(c, 'bad_json');
      }
      return this.onText(c, Buffer.from(plain).toString('utf8'));
    }
    // A sealed channel never goes back to clear text.
    if (c.noise !== undefined) return this.fail(c, 'bad_json');
    return this.onText(c, data.toString('utf8'));
  }

  private onText(c: ClientInfo, text: string): void {
    if (text.length > MAX_FRAME_BYTES) return this.fail(c, 'too_large');
    let msg: Record<string, unknown>;
    try {
      const v: unknown = JSON.parse(text);
      if (typeof v !== 'object' || v === null || Array.isArray(v)) throw new Error('not an object');
      msg = v as Record<string, unknown>;
    } catch {
      return this.fail(c, 'bad_json');
    }

    if (!c.authed) {
      if (msg.type !== 'hello') return this.fail(c, 'unauthorized');
      this.helloCount += 1;
      return this.hello(c, msg);
    }
    const id = typeof msg.id === 'number' ? msg.id : undefined;
    // A phone waiting to be let in is authenticated — the hub knows which
    // device it is — and authorised for nothing. Above all it must not be able
    // to approve itself, which would make the queue a formality.
    if (c.pending && (msg.type === 'cmd' || msg.type === 'req')) {
      const why = { code: 'unauthorized', message: 'waiting to be let in' } as const;
      // A `res` must carry the id it answers; without one there is nothing to
      // answer, so that is a bad request rather than an unauthorised one.
      if (msg.type === 'req') {
        return id === undefined
          ? this.sendTo(c.ws, { type: 'error', code: 'bad_args', message: 'missing id' })
          : this.sendTo(c.ws, { type: 'res', id, ok: false, ...why });
      }
      return this.sendTo(c.ws, { type: 'error', ...(id !== undefined ? { id } : {}), ...why });
    }
    switch (msg.type) {
      case 'cmd':
        if (c.setupOnly) return this.sendTo(c.ws, { type: 'error', ...(id !== undefined ? { id } : {}), code: 'unsupported', message: 'setup only' });
        return this.command(c, id, msg);
      case 'req':
        if (c.setupOnly && msg.op !== 'wifi.scan' && msg.op !== 'setup.apply') {
          if (id === undefined) return this.sendTo(c.ws, { type: 'error', code: 'bad_args', message: 'missing id' });
          return this.sendTo(c.ws, { type: 'res', id, ok: false, code: 'unsupported', message: 'setup only' });
        }
        return this.request(c, id, msg);
      default:
        this.sendTo(c.ws, { type: 'error', ...(id !== undefined ? { id } : {}), code: 'unsupported' });
    }
  }

  private fail(c: ClientInfo, code: ErrorCode): void {
    this.sendTo(c.ws, { type: 'error', code });
    if (!c.authed || code === 'too_large') c.ws.close();
  }

  private hello(c: ClientInfo, msg: Record<string, unknown>): void {
    // Counted here rather than at accept, as the firmware does: the answer
    // then travels on the sealed channel, where a client can read it.
    // A phone that is only asking does not take one of the slots, so it is
    // never turned away as busy.
    if (!c.pending && this.clientCount >= MAX_CLIENTS) {
      this.sendTo(c.ws, { type: 'error', code: 'busy' });
      c.ws.close();
      return;
    }
    if (msg.v !== PROTOCOL_VERSION) {
      this.sendTo(c.ws, { type: 'error', code: 'version' });
      c.ws.close();
      return;
    }
    // The handshake already said which device this is; a token on top adds
    // nothing to check.
    // The list is read again here, as the firmware reads it: a key revoked
    // between the handshake and the hello must not get in on the strength of
    // having been allowed a moment ago.
    const viaNoise = c.noise !== undefined && (c.pending || (c.deviceKey !== undefined && this.allowedDeviceKeys.has(c.deviceKey)));
    const viaToken = viaNoise || (typeof msg.token === 'string' && constantTimeEqual(msg.token, this.opts.token));
    const typed = typeof msg.token === 'string' ? msg.token.replace(/[-\s]/g, '').toUpperCase() : '';
    const viaSetup = !viaToken && this.opts.setupCode !== null && constantTimeEqual(typed, this.opts.setupCode);
    if (!viaToken && !viaSetup) {
      const f = this.failures.get(c.ip) ?? { count: 0, until: 0 };
      f.count += 1;
      f.until = Date.now() + this.opts.lockoutMs;
      this.failures.set(c.ip, f);
      this.sendTo(c.ws, { type: 'error', code: 'unauthorized' });
      c.ws.close();
      return;
    }
    this.failures.delete(c.ip);
    clearTimeout(c.helloTimer);
    c.authed = true;
    c.setupOnly = viaSetup;
    if (c.pending && this.pending !== null) {
      // The client names itself; the hub cannot tell a browser from a phone by
      // its key, and the person deciding needs to recognise the thing in hand.
      const browser = typeof msg.client === 'string' && msg.client.includes('web');
      this.pending = { ...this.pending, kind: browser ? 'browser' : 'phone' };
      for (const other of this.clients) {
        if (other !== c && other.authed && !other.pending) {
          this.sendTo(other.ws, {
            type: 'device_pending',
            fingerprint: fingerprint(fromHex(this.pending.key) ?? new Uint8Array(32)),
            kind: this.pending.kind,
          });
        }
      }
    }
    this.sendTo(c.ws, {
      type: 'welcome',
      v: PROTOCOL_VERSION,
      // A phone that has not been let in is told the hub's name and nothing
      // else: where the home is, what network it is on and when its sun sets
      // are all facts about the household.
      hub: c.pending ? { name: this.hubInfo().name, fw: '', time: 0, tz: 'UTC', synced: false } : this.hubInfo(),
      ...(viaSetup ? { setup: true } : {}),
      ...(c.pending ? { pending: true } : {}),
    });
    if (!viaSetup && !c.pending) this.sendSnapshot(c.ws);
  }

  /** Send the whole picture, in parts of `snapshotChunk` entities if configured. */
  private sendSnapshot(ws: WebSocket): void {
    const n = this.opts.snapshotChunk > 0 ? this.opts.snapshotChunk : Math.max(1, this.entities.length);
    let part = 0;
    for (let i = 0; i < this.entities.length || part === 0; i += n) {
      const lastEntities = i + n >= this.entities.length;
      this.sendTo(ws, {
        type: 'snapshot',
        part: part++,
        last: lastEntities,
        entities: this.entities.slice(i, i + n),
        ...(lastEntities
          ? {
              chips: this.chips,
              rules: this.rules,
              schedules: this.schedules,
              timers: this.timerList(),
              scenes: this.scenes,
              buttons: this.buttons.map((b) => ({ ...b, bound_to: b.bound_to ?? 0 })),
              groups: this.groups,
              devices: this.allowedDevices.map(({ key, ...d }) => d),
              // Whoever opens the app after the knock still has to be able to
              // say yes, so the request travels in the snapshot as well.
              pending:
                this.pending === null
                  ? []
                  : [{ fingerprint: fingerprint(fromHex(this.pending.key) ?? new Uint8Array(32)), kind: this.pending.kind }],
            }
          : {}),
      });
      if (lastEntities) break;
    }
  }

  /** Re-send the snapshot to every client (what the real hub does after an event overflow). */
  resync(): void {
    for (const c of this.clients) if (c.authed && !c.setupOnly && !c.pending) this.sendSnapshot(c.ws);
  }

  /** Add `count` plain switches (ids from 0x0200) to the home, before clients connect. */
  addEntities(count: number): void {
    for (let i = 0; i < count; i++) {
      this.entities.push({
        id: 0x0200 + i,
        name: null,
        room: null,
        icon: null,
        chip: 1,
        device: 'switch',
        attrs: [attr(0x01, 'on_off', 'bool', ['r', 'w', 'rep'], false)],
      });
    }
  }

  // ---- commands ---------------------------------------------------------------

  private command(c: ClientInfo, id: number | undefined, msg: Record<string, unknown>): void {
    const err = (code: ErrorCode, message?: string) =>
      this.sendTo(c.ws, { type: 'error', ...(id !== undefined ? { id } : {}), code, ...(message ? { message } : {}) });
    if (id === undefined) return err('bad_args', 'missing id');
    const entity = this.entities.find((e) => e.id === msg.entity);
    if (!entity) return err('not_found', 'entity');
    const a = entity.attrs.find((x) => x.id === msg.attr);
    if (!a) return err('not_found', 'attr');
    if (!a.flags.includes('w')) return err('read_only');
    if (!valueFits(a.vt, msg.value)) return err('bad_args', `value does not fit ${a.vt}`);

    this.sendTo(c.ws, { type: 'accepted', id, seq: this.seq++ });
    const chip = this.chips.find((x) => x.id === entity.chip);
    const status: AckStatus = this.forceAck ?? (chip && chip.status === 'ready' ? 'ok' : 'unreachable');
    this.record({ kind: 'command', what: 'app', entity: entity.id, attr: a.id, value: msg.value as Value });
    if (status !== 'ok') this.record({ kind: 'command_failed', what: status, entity: entity.id, attr: a.id });
    setTimeout(() => {
      if (status === 'ok') this.setValue(entity.id, a.id, msg.value as Value);
      this.sendTo(c.ws, { type: 'ack', id, status });
    }, this.opts.ackDelayMs);
  }

  // ---- management requests ----------------------------------------------------

  private request(c: ClientInfo, id: number | undefined, msg: Record<string, unknown>): void {
    if (id === undefined) return this.sendTo(c.ws, { type: 'error', code: 'bad_args', message: 'missing id' });
    const args = (typeof msg.args === 'object' && msg.args !== null ? msg.args : {}) as Record<string, unknown>;
    const ok = (result?: Record<string, unknown>) =>
      this.sendTo(c.ws, { type: 'res', id, ok: true, ...(result ? { result } : {}) });
    const no = (code: ErrorCode, message?: string) =>
      this.sendTo(c.ws, { type: 'res', id, ok: false, code, ...(message ? { message } : {}) });

    switch (msg.op) {
      case 'name.set': {
        if (typeof args.entity !== 'number') return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'entity');
        if (typeof args.name !== 'string' || !/^[a-z][a-z0-9_]{0,22}$/.test(args.name)) return no('bad_args', 'name');
        if (this.entities.some((x) => x.name === args.name && x.id !== e.id)) return no('bad_args', 'name in use');
        e.name = args.name;
        this.broadcast({ type: 'entity', op: 'add', entity: e });
        return ok();
      }
      case 'name.clear': {
        if (typeof args.entity !== 'number') return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'entity');
        e.name = null;
        this.broadcast({ type: 'entity', op: 'add', entity: e });
        return ok();
      }
      case 'room.set': {
        if (typeof args.entity !== 'number') return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'entity');
        if (typeof args.room !== 'string') return no('bad_args', 'room');
        const room = args.room.trim();
        // The hub's rule (`valid_entity_name`): at most 15 characters, no stray
        // space at the edges, at least one letter, and only letters, digits,
        // spaces and a little punctuation.
        const chars = [...room].length;
        const valid =
          room === args.room &&
          chars > 0 &&
          chars <= 15 &&
          /\p{L}/u.test(room) &&
          /^[\p{L}\p{N} .,&'()_-]+$/u.test(room);
        if (!valid) {
          return no('bad_args', 'room: up to 15 characters, letters and spaces');
        }
        e.room = room;
        this.broadcast({ type: 'entity', op: 'add', entity: e });
        return ok();
      }
      case 'room.clear': {
        if (typeof args.entity !== 'number') return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'entity');
        e.room = null;
        this.broadcast({ type: 'entity', op: 'add', entity: e });
        return ok();
      }
      case 'icon.set': {
        if (typeof args.entity !== 'number') return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'entity');
        if (typeof args.icon !== 'string') return no('bad_args', 'icon');
        // The hub's rule (core/entity_icons.hpp::valid_icon_slug): a-z first, then
        // a-z 0-9 and '-', no trailing dash, at most 15 bytes. The hub stores a slug
        // it has never heard of as it came — the picture is the app's business.
        if (!/^[a-z][a-z0-9-]{0,14}$/.test(args.icon) || args.icon.endsWith('-')) {
          return no('bad_args', 'icon: up to 15 characters, a-z 0-9 and -');
        }
        e.icon = args.icon;
        this.broadcast({ type: 'entity', op: 'add', entity: e });
        return ok();
      }
      case 'icon.clear': {
        if (typeof args.entity !== 'number') return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'entity');
        e.icon = null;
        this.broadcast({ type: 'entity', op: 'add', entity: e });
        return ok();
      }
      case 'rule.add': {
        if (this.rules.length >= MAX_RULES) return no('table_full');
        const rule = this.parseRule(args);
        if ('code' in rule) return no(rule.code, rule.message);
        this.rules.push({ ...rule, index: this.rules.length });
        this.broadcast({ type: 'rules', rules: this.rules });
        return ok({ index: this.rules.length - 1 });
      }
      case 'rule.del': {
        const i = args.index;
        if (typeof i !== 'number' || !Number.isInteger(i) || i < 0 || i >= this.rules.length) return no('not_found', 'index');
        this.rules.splice(i, 1);
        this.rules.forEach((r, k) => (r.index = k));
        this.broadcast({ type: 'rules', rules: this.rules });
        return ok();
      }
      case 'schedule.add': {
        if (this.schedules.length >= MAX_SCHEDULES) return no('table_full');
        const s = this.parseSchedule(args);
        if ('code' in s) return no(s.code, s.message);
        this.schedules.push({ ...s, index: this.schedules.length });
        this.broadcast({ type: 'schedules', schedules: this.schedules });
        return ok({ index: this.schedules.length - 1 });
      }
      case 'schedule.del': {
        const i = args.index;
        if (typeof i !== 'number' || !Number.isInteger(i) || i < 0 || i >= this.schedules.length) return no('not_found', 'index');
        this.schedules.splice(i, 1);
        this.schedules.forEach((s, k) => (s.index = k));
        this.broadcast({ type: 'schedules', schedules: this.schedules });
        return ok();
      }
      case 'timer.add': {
        if (this.timers.length >= MAX_TIMERS) return no('table_full');
        if (args.scene !== undefined) {
          const delay = args.delay_s;
          if (args.entity !== undefined || args.action !== undefined) return no('bad_args', 'scene excludes entity/action');
          if (typeof args.scene !== 'string' || !/^[a-z][a-z0-9_]{0,22}$/.test(args.scene)) return no('bad_args', 'scene: a scene name');
          if (!this.scenes.some((s) => s.name === args.scene)) return no('not_found', 'no such scene');
          if (typeof delay !== 'number' || !Number.isInteger(delay) || delay < 1 || delay > 86_400 * 7) return no('bad_args', 'delay_s');
          const entry: TimerEntry = {
            entity: 0xfffe,
            attr: 0,
            action: 'on',
            scene: args.scene,
            dueAt: Date.now() + delay * 1000,
            handle: setTimeout(() => this.fireTimer(entry), delay * 1000),
          };
          this.timers.push(entry);
          this.broadcast({ type: 'timers', timers: this.timerList() });
          return ok({ index: this.timers.length - 1 });
        }
        const e = this.entities.find((x) => x.id === args.entity);
        const action = args.action;
        const delay = args.delay_s;
        if (!e) return no('not_found', 'entity');
        if (action !== 'on' && action !== 'off' && action !== 'toggle') return no('bad_args', 'action');
        if (typeof delay !== 'number' || !Number.isInteger(delay) || delay < 1 || delay > 86_400 * 7) return no('bad_args', 'delay_s');
        const onoff = e.attrs.find((a) => a.name === 'on_off');
        if (!onoff) return no('bad_args', 'entity has no on_off');
        const entry: TimerEntry = {
          entity: e.id,
          attr: onoff.id,
          action,
          dueAt: Date.now() + delay * 1000,
          handle: setTimeout(() => this.fireTimer(entry), delay * 1000),
        };
        this.timers.push(entry);
        this.broadcast({ type: 'timers', timers: this.timerList() });
        return ok({ index: this.timers.length - 1 });
      }
      case 'timer.cancel': {
        const i = args.index;
        if (typeof i !== 'number' || !Number.isInteger(i) || i < 0 || i >= this.timers.length) return no('not_found', 'index');
        clearTimeout(this.timers[i]!.handle);
        this.timers.splice(i, 1);
        this.broadcast({ type: 'timers', timers: this.timerList() });
        return ok();
      }
      case 'button.set':
      case 'button.clear': {
        const b = this.remote(args.entity);
        if (b === null) return no('not_found', 'no such button');
        const g = args.gesture;
        if (!GESTURE_NAMES.includes(g as GestureName)) return no('bad_args', 'gesture');
        if (!b.seen.includes(g as GestureName) && g !== 'double' && g !== 'triple') {
          return no('bad_args', 'that key has not been pressed yet');
        }
        const rest = b.gestures.filter((x) => x.gesture !== g);
        if (msg.op === 'button.clear') {
          b.gestures = rest;
          this.resync();
          return ok();
        }
        if (b.bound_to !== null && (g === 'double' || g === 'triple')) {
          return no('bad_args', 'it is bound: no double press');
        }
        const op = args.op;
        if (!BUTTON_OPS.includes(op as ButtonOp)) return no('bad_args', 'op');
        const row: ButtonGesture = { gesture: g as GestureName, op: op as ButtonOp };
        // A key can switch a whole group instead of one device: `group` takes the place of
        // `target` for toggle and set (core/app_requests.hpp, button_set).
        if ('group' in args && (op === 'toggle' || op === 'set')) {
          const gid = args.group;
          if (typeof gid !== 'number' || !this.groups.some((x) => x.id === gid)) {
            return no('not_found', 'no such group');
          }
          if (op === 'set' && typeof args.value !== 'boolean') return no('bad_args', 'value: true or false');
          row.group = gid;
          if (op === 'set') row.value = args.value as Value;
          b.gestures = [...rest, row];
          this.resync();
          return ok();
        }
        if (op === 'scene') {
          const sc = this.scenes.find((x) => x.name === args.scene);
          if (!sc) return no('not_found', 'no such scene');
          row.scene = sc.name;
        } else if (op !== 'none') {
          const e = this.entities.find((x) => x.id === args.target);
          if (!e) return no('not_found', 'no such entity');
          const wants = op === 'dim_up' || op === 'dim_down' ? 'brightness' : 'on_off';
          const a = e.attrs.find((x) => x.name === wants);
          if (!a) return no('bad_args', wants === 'brightness' ? 'target has no brightness' : 'target has no on/off switch');
          if (!a.flags.includes('w')) return no('read_only', 'attribute is read-only');
          row.target = e.id;
          if (op === 'set') {
            if (!valueFits(a.vt, args.value)) return no('bad_args', 'value does not fit the attribute');
            row.value = args.value as Value;
          }
        }
        b.gestures = [...rest, row];
        this.resync();
        return ok();
      }
      case 'button.learn': {
        // The real hub starts counting presses for this remote; the mock has no presses to
        // count, so there is nothing to do but agree it is a remote.
        const b = this.remote(args.entity);
        if (b === null) return no('not_found', 'no such button');
        return ok();
      }
      case 'button.bind':
      case 'button.unbind': {
        const b = this.remote(args.entity);
        if (b === null) return no('not_found', 'no such button');
        if (msg.op === 'button.unbind') {
          b.bound_to = null;
          b.bound_group = null;
          b.bind_pending = false;
          this.resync();
          return ok();
        }
        // A bound remote sends its presses to the device, so the hub never counts a
        // second one: a remote whose keys already do something keeps doing it.
        if (b.gestures.some((g) => g.gesture === 'double' || g.gesture === 'triple')) {
          return no('bad_args', 'its keys do something; clear them');
        }
        // A whole group instead of one device: the radio binds the remote to every member,
        // which is the same promise for a room full of lamps.
        if ('group' in args) {
          const gid = args.group;
          if (typeof gid !== 'number') return no('bad_args', 'group');
          const g = this.groups.find((x) => x.id === gid);
          if (!g) return no('not_found', 'no such group');
          if (g.members.length === 0) return no('bad_args', 'that group has nobody in it');
          for (const m of g.members) {
            const member = this.entities.find((x) => x.id === m);
            if (!member || !member.attrs.some((a) => a.name === 'on_off' && a.flags.includes('w'))) {
              return no('not_found', 'a member of that group is gone');
            }
            if ((m >> 8) !== (b.entity >> 8)) return no('bad_args', 'that group is not all on this radio');
          }
          b.bound_to = null;
          b.bound_group = gid;
          b.bind_pending = true;
          this.resync();
          return ok();
        }
        const e = this.entities.find((x) => x.id === args.target);
        if (!e) return no('not_found', 'no such entity');
        if (!e.attrs.some((a) => a.name === 'on_off' && a.flags.includes('w'))) {
          return no('bad_args', 'target has no on/off switch');
        }
        b.bound_to = e.id;
        b.bound_group = null;
        b.bind_pending = true;
        this.resync();
        return ok();
      }
      case 'group.put': {
        const visible = args.visible !== false;
        const name = args.name;
        if (visible && (typeof name !== 'string' || name.trim() === '' || name.length > 15)) {
          return no('bad_args', 'name');
        }
        const list = args.members;
        if (!Array.isArray(list) || list.length < 1 || list.length > 8) return no('bad_args', 'members: 1..8 devices');
        const members: number[] = [];
        for (const raw of list) {
          const e = this.entities.find((x) => x.id === raw);
          if (!e) return no('not_found', 'no such entity');
          const a = e.attrs.find((x) => x.name === 'on_off');
          if (!a || !a.flags.includes('w')) return no('bad_args', 'not a device that switches on and off');
          if (members.includes(e.id)) return no('bad_args', 'the same device twice');
          members.push(e.id);
        }
        const room = typeof args.room === 'string' && args.room !== '' ? args.room : null;
        const wanted = typeof args.id === 'number' ? args.id : 0;
        const at = wanted !== 0 ? this.groups.findIndex((g) => g.id === wanted) : -1;
        if (wanted !== 0 && at < 0) return no('not_found', 'no such group');
        if (at < 0 && this.groups.length >= 16) return no('table_full', 'group table is full');
        // What the group is. Saying nothing keeps what it had (a rename must not take the
        // picture away); null takes it off. The same rule as the hub's.
        let icon: string | null = at >= 0 ? (this.groups[at]?.icon ?? null) : null;
        if ('icon' in args) {
          if (args.icon === null) icon = null;
          else if (typeof args.icon === 'string' && /^[a-z][a-z0-9-]{0,14}$/.test(args.icon)) icon = args.icon;
          else return no('bad_args', 'icon: up to 15 characters, a-z 0-9 and -');
        }
        const id = at >= 0 ? wanted : this.nextGroupId++;
        const g: Group = { id, name: visible ? String(name) : '', room, icon, visible, members };
        if (at >= 0) this.groups[at] = g;
        else this.groups.push(g);
        this.resync();
        // Every create-and-return op answers with `index`, and the hub's group.put is no
        // exception; a mock that says `id` lets the app read a key the hub never sends.
        return ok({ index: id });
      }
      case 'group.del': {
        const i = this.groups.findIndex((g) => g.id === args.id);
        if (i < 0) return no('not_found', 'no such group');
        const used = this.buttons.some(
          (b) => b.bound_group === args.id || b.gestures.some((x) => x.group === args.id),
        );
        if (used) return no('bad_args', 'a remote switches this group; clear that key first');
        this.groups.splice(i, 1);
        this.resync();
        return ok();
      }
      case 'group.apply': {
        const g = this.groups.find((x) => x.id === args.id);
        if (!g) return no('not_found', 'no such group');
        const op = args.op;
        if (op !== 'on' && op !== 'off' && op !== 'toggle') return no('bad_args', 'op: on, off or toggle');
        // The same rule the hub applies: an unknown value counts as on, so a toggle with
        // anything possibly lit turns the group off.
        const stateOf = (id: number) => {
          const e = this.entities.find((x) => x.id === id);
          const a = e?.attrs.find((x) => x.name === 'on_off');
          return a === undefined || a.value === null || a.value === undefined ? true : a.value === true;
        };
        const target = op === 'toggle' ? !g.members.some(stateOf) : op === 'on';
        let sent = 0;
        for (const id of g.members) {
          if (stateOf(id) === target) continue;
          const e = this.entities.find((x) => x.id === id);
          const a = e?.attrs.find((x) => x.name === 'on_off');
          if (!e || !a) continue;
          a.value = target;
          this.broadcast({ type: 'state', entity: e.id, attr: a.id, value: target });
          sent += 1;
        }
        return ok({ sent, skipped: g.members.length - sent });
      }
      case 'scene.put': {
        const name = args.name;
        if (typeof name !== 'string' || !/^[a-z][a-z0-9_]{0,22}$/.test(name)) return no('bad_args', 'name');
        const list = args.actions;
        if (!Array.isArray(list) || list.length < 1 || list.length > 8) return no('bad_args', 'actions: 1..8 items');
        const actions: Scene['actions'] = [];
        for (const raw of list as Record<string, unknown>[]) {
          const e = this.entities.find((x) => x.id === raw?.entity);
          if (!e) return no('not_found', 'no such entity');
          const a = e.attrs.find((x) => x.id === raw.attr);
          if (!a) return no('not_found', 'no such attribute');
          if (!a.flags.includes('w')) return no('read_only', 'action: attribute is read-only');
          if (!valueFits(a.vt, raw.value)) return no('bad_args', 'action value does not fit the attribute');
          if (actions.some((x) => x.entity === e.id && x.attr === a.id)) return no('bad_args', 'the same attribute twice');
          actions.push({ entity: e.id, attr: a.id, value: raw.value as Value });
        }
        const i = this.scenes.findIndex((x) => x.name === name);
        if (i < 0 && this.scenes.length >= 8) return no('table_full', 'scene table is full');
        if (i >= 0) this.scenes[i] = { name, actions };
        else this.scenes.push({ name, actions });
        this.resync();
        return ok();
      }
      case 'scene.del': {
        const i = this.scenes.findIndex((x) => x.name === args.name);
        if (i < 0) return no('not_found', 'no such scene');
        const used =
          this.schedules.some((s) => s.scene === args.name) ||
          this.timers.some((t) => t.scene === args.name) ||
          this.rules.some((r) => 'scene' in r.then && r.then.scene === args.name);
        if (used) return no('bad_args', 'scene is used by a schedule, timer or rule');
        this.scenes.splice(i, 1);
        this.resync();
        return ok();
      }
      case 'scene.apply': {
        const sc = this.scenes.find((x) => x.name === args.name);
        if (!sc) return no('not_found', 'no such scene');
        return ok(this.applyScene(sc));
      }
      case 'history': {
        // Same arguments and limits as the real hub's core::app::history_parse; newest first, strictly older than `before`.
        const { before, limit, entity } = args;
        if (before !== undefined && (typeof before !== 'number' || !Number.isInteger(before) || before < 0 || before > 0xffffffff)) return no('bad_args', 'before');
        if (limit !== undefined && (typeof limit !== 'number' || !Number.isInteger(limit) || limit < 1 || limit > HISTORY_PAGE)) return no('bad_args', 'limit: 1..24');
        if (entity !== undefined && (typeof entity !== 'number' || !Number.isInteger(entity) || entity < 0 || entity > 0xffff)) return no('bad_args', 'entity');
        const aboutEntity = (e: MockEvent) => ['state', 'command', 'command_failed', 'reconcile', 'pairing', 'rule'].includes(e.kind as string) && e.entity === entity;
        const now = Date.now();
        const matching = this.events.filter((e) => (before === undefined || before === 0 || e.seq < before) && (entity === undefined || aboutEntity(e)));
        const take = limit ?? HISTORY_PAGE;
        const page = matching
          .slice(-take)
          .reverse()
          .map(({ at, ...e }): HistoryEvent => ({ ...e, age: Math.max(0, Math.round((now - at) / 1000)) }));
        const oldest = this.events[0]?.seq ?? 0;
        const latest = this.events[this.events.length - 1]?.seq ?? 0;
        return ok({ now: Math.floor(now / 1000), latest, oldest, more: matching.length > take, events: page });
      }
      case 'wifi.scan': {
        return ok({ networks: [...this.networks].sort((a, b) => b.rssi - a.rssi) });
      }
      case 'wifi.set': {
        const { ssid, password } = args;
        if (typeof ssid !== 'string' || ssid.length < 1 || new TextEncoder().encode(ssid).length > 32 || /[\u0000-\u001f]/.test(ssid)) return no('bad_args', 'ssid: 1..32 bytes');
        if (typeof password !== 'string') return no('bad_args', 'password');
        const hex64 = password.length === 64 && /^[0-9a-fA-F]+$/.test(password);
        if (password !== '' && !hex64 && (password.length < 8 || password.length > 63)) return no('bad_args', 'password: empty (open network), or 8..63 characters');
        // The real hub answers, then drops every connection while it tries the new network, and goes back if
        // it cannot join. The mock does the same, with a short trial.
        const net = this.networks.find((n) => n.ssid === ssid);
        const works = !!net && (!net.secure || password === 'goodpass1');
        const entry = { ssid, password, kept: works };
        this.wifiRequests.push(entry);
        setTimeout(() => {
          this.dropAll();
          if (works) this.wifi = { ssid, rssi: net!.rssi, ip: '192.168.0.77' };
        }, 30);
        return ok();
      }
      case 'setup.apply': {
        // Like the real hub: validate, answer, then (after a moment) drop everyone, switch to the new network and take
        // the new token. A network that does not exist, or a wrong password, leaves it on no network, still in setup.
        const { ssid, password, token, key } = args;
        if (typeof ssid !== 'string' || ssid.length < 1 || new TextEncoder().encode(ssid).length > 32 || /[\u0000-\u001f]/.test(ssid)) return no('bad_args', 'ssid: 1..32 bytes');
        if (typeof password !== 'string') return no('bad_args', 'password');
        const hex64 = password.length === 64 && /^[0-9a-fA-F]+$/.test(password);
        if (password !== '' && !hex64 && (password.length < 8 || password.length > 63)) return no('bad_args', 'password: empty (open network), or 8..63 characters');
        if (typeof token !== 'string' || !/^[\x21-\x7e]{8,64}$/.test(token)) return no('bad_args', 'token: 8..64 printable characters');
        // The phone's own key, optional on the wire for an older app, and the
        // one moment this hub can learn its first device.
        if (key !== undefined && (typeof key !== 'string' || !/^[0-9a-f]{64}$/i.test(key))) {
          return no('bad_args', 'key: 64 hex characters');
        }
        const net = this.networks.find((n) => n.ssid === ssid);
        const works = !!net && (!net.secure || password === 'goodpass1');
        this.setupRequests.push({ ssid, password, token, kept: works, ...(typeof key === 'string' ? { key: key.toLowerCase() } : {}) });
        if (typeof key === 'string') {
          this.allowedDeviceKeys.add(key.toLowerCase());
          this.allowedDevices.push({
            name: 'setup',
            fingerprint: fingerprint(fromHex(key) ?? new Uint8Array(32)),
            kind: 'phone',
            last_seen: Math.floor(Date.now() / 1000),
            key: key.toLowerCase(),
          });
          // From now on this hub has somebody to ask, so a newcomer can queue
          // — and it no longer takes just anybody on the token.
          this.everEnrolled = true;
        }
        setTimeout(() => {
          this.opts.token = token;
          this.dropAll();
          if (works) this.wifi = { ssid, rssi: net!.rssi, ip: '192.168.0.77' };
        }, 30);
        return ok();
      }
      case 'location.set': {
        const { lat, lon } = args;
        if (typeof lat !== 'number' || typeof lon !== 'number' || !Number.isFinite(lat) || !Number.isFinite(lon)) return no('bad_args', 'lat and lon: numbers');
        if (lat < -90 || lat > 90 || lon < -180 || lon > 180) return no('bad_args', 'lat -90..90, lon -180..180');
        this.location = { lat, lon };
        this.broadcast({ type: 'hub', hub: this.hubInfo() });
        return ok();
      }
      case 'location.clear': {
        this.location = null;
        this.broadcast({ type: 'hub', hub: this.hubInfo() });
        return ok();
      }
      case 'presence.report': {
        // The phone says where its owner is. It becomes an entity, exactly like on
        // the real hub, and the value goes out as an ordinary STATE — so a rule
        // watching it fires the same way it would for a motion sensor.
        const { name, home } = args;
        if (typeof name !== 'string' || name.length === 0) return no('bad_args', 'name');
        if (typeof home !== 'boolean') return no('bad_args', 'home: true or false');
        let phone = this.phones.find((p) => p.name === name);
        if (!phone) {
          // The hub's own entity id range for phones (core/presence.hpp).
          const entity = 0x0f80 + this.phones.length;
          phone = { name, entity, home };
          this.phones.push(phone);
          const phoneEntity: Entity = {
            id: entity,
            name,
            room: null,
            icon: null,
            chip: 0xfe,
            device: 'phone',
            attrs: [attr(0x52, 'home', 'bool', ['r', 'rep'], home)],
          };
          this.entities.push(phoneEntity);
          this.broadcast({ type: 'entity', op: 'add', entity: phoneEntity });
        } else {
          phone.home = home;
          this.setValue(phone.entity, 0x52, home);
        }
        return ok({ index: phone.entity });
      }
      case 'presence.list': {
        return ok({ phones: this.phones.map((p) => ({ entity: p.entity, name: p.name, known: true, home: p.home })) });
      }
      case 'presence.remove': {
        const { entity } = args;
        if (typeof entity !== 'number') return no('bad_args', 'entity');
        const i = this.phones.findIndex((p) => p.entity === entity);
        if (i < 0) return no('not_found', 'no such phone');
        this.phones.splice(i, 1);
        const e = this.entities.findIndex((x) => x.id === entity);
        if (e >= 0) {
          this.entities.splice(e, 1);
          this.broadcast({ type: 'entity', op: 'remove', id: entity });
        }
        return ok();
      }
      case 'pair': {
        let seconds = 180;
        if (args.seconds !== undefined) {
          if (typeof args.seconds !== 'number' || !Number.isInteger(args.seconds) || args.seconds < 1 || args.seconds > 254) return no('bad_args', 'seconds: 1..254');
          seconds = args.seconds;
        }
        this.pairCalls.push(seconds);
        return ok();
      }
      case 'identify': {
        if (typeof args.entity !== 'number' || !Number.isInteger(args.entity)) return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'no such entity');
        if (e.chip !== 1 && e.chip !== 3) return no('bad_args', 'not an identifiable device');
        this.identifyCalls.push(e.id);
        return ok();
      }
      case 'unpair': {
        if (typeof args.entity !== 'number' || !Number.isInteger(args.entity)) return no('bad_args', 'entity');
        const e = this.entities.find((x) => x.id === args.entity);
        if (!e) return no('not_found', 'no such entity');
        if (e.chip !== 1 && e.chip !== 3) return no('bad_args', 'not a removable device');
        this.entities = this.entities.filter((x) => x.id !== e.id);
        this.unpairCalls.push(e.id);
        this.resync(); // the real hub re-sends the snapshot when a device goes away
        return ok();
      }
      case 'matter.commission': {
        // The app hands the bytes it read from the air; the hub's Matter stack parses
        // them. The kinds are the ones the app knows: 0 — the commissioning service
        // data (only identifies the device), 1 — the enhanced advertisement (the whole
        // onboarding payload), 2 — the payload of a QR code.
        const { kind, payload } = args;
        if (kind !== 0 && kind !== 1 && kind !== 2) return no('bad_args', 'kind: 0, 1 or 2');
        if (typeof payload !== 'string' || payload.length % 2 !== 0 || !/^[0-9a-f]*$/.test(payload)) {
          return no('bad_args', 'payload: hex');
        }
        const bytes = payload.length / 2;
        if (kind === 0 && bytes !== 7) return no('bad_args', 'payload: 7 bytes of service data');
        if (kind !== 0 && bytes < 11) return no('bad_args', 'payload: at least 11 bytes');
        this.matterCalls.push({ kind, payload });
        // The hub starts the attempt; the Matter chip reports how far it got (a `matter` push).
        this.matter = { state: 'scanning', code: 'ok', entity: 0, message: 'the hub is working on it' };
        // The real hub pushes the initial state right away (it is what the Matter
        // co-processor reports once the server image has queued the payload and
        // kicked the swap — a MatterResult{Scanning,Ok} frame). Without it, the
        // app never sees matterBusy = true and never cancels on unmount.
        this.broadcast({ type: 'matter', state: 'scanning', code: 'ok', entity: 0, message: this.matter.message });
        return ok({ state: 'started' });
      }
      case 'matter.status': {
        const m = this.matter;
        const base = m
          ? { state: m.state, entity: m.entity, code: m.code, message: m.message }
          : { state: 'idle', entity: 0, code: 'ok', message: '' };
        // The open commissioning window rides along, so a client that
        // reconnects still sees the code of a window it opened before.
        if (this.share) return ok({ ...base, share: this.share });
        return ok(base);
      }
      case 'matter.commission.cancel': {
        // The app says the person left the "Find devices" screen. The hub resets
        // the status on its side (so the next client sees a clean slate) and
        // tells the Matter chip to stop. The mock counts the calls, as it does
        // for the other side of the attempt, so a test can assert it.
        this.matterCancelCalls += 1;
        this.matter = null;
        return ok();
      }
      case 'matter.share': {
        const seconds = typeof args?.seconds === 'number' ? args.seconds : 300;
        if (seconds < 1 || seconds > 900) return no('bad_args', 'seconds: 1..900');
        const expires_at = Math.floor(Date.now() / 1000) + seconds;
        // The real hub opens the window on the Matter co-processor, which reads
        // the device's own setup code out of CHIP — so the code arrives a
        // moment later, in the `matter` push, and not with this reply.  The
        // mock answers right away (so a test does not have to wait) but keeps
        // the same shape: the reply says the request was accepted.
        this.share = { code: '3497-0112-332', qr: 'MT:Y.K9042C00KA0648G00', expires_at };
        this.broadcast({
          type: 'matter',
          state: 'idle',
          code: 'ok',
          entity: 0,
          message: '',
          share: this.share,
        });
        return ok({ accepted: true, expires_at });
      }
      case 'ota.start': {
        const { chip, url, sha256 } = args;
        if (chip !== 1 && chip !== 2) return no('bad_args', 'chip: 1 or 2');
        if (typeof url !== 'string' || !/^https?:\/\//.test(url)) return no('bad_args', 'url: http(s)');
        if (typeof sha256 !== 'string' || !/^[0-9a-fA-F]{64}$/.test(sha256)) return no('bad_args', 'sha256: 64 hex characters');
        this.ota = { state: 'downloading', pct: 0, chip, message: 'starting…' };
        return ok();
      }
      case 'ota.status': {
        const o = this.ota;
        if (!o) return ok({ state: 'idle', pct: 0, chip: 0, message: '' });
        if (o.state === 'downloading') {
          o.pct = Math.min(100, o.pct + 25);
          o.message = `downloading ${o.pct} %`;
          if (o.pct >= 100) o.state = 'verifying';
        } else if (o.state === 'verifying') {
          o.state = 'done';
          o.message = 'verified';
        }
        return ok({ state: o.state, pct: o.pct, chip: o.chip, message: o.message });
      }
      case 'access.get': {
        return ok({
          token: this.opts.token,
          fingerprint: 'AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99',
          remote: this.relayUrl !== null,
          relay_url: this.relayUrl ?? '',
        });
      }
      case 'access.token.set': {
        const { token } = args;
        if (typeof token !== 'string' || token.length < 8 || token.length > 64) return no('bad_args', 'token: 8..64 characters');
        if (/[^\x21-\x7e]/.test(token)) return no('bad_args', 'token: printable ASCII without spaces');
        this.opts.token = token;
        return ok();
      }
      case 'access.relay.set': {
        const { url, secret } = args;
        if (typeof url !== 'string' || !/^(wss?|https?):\/\//.test(url)) return no('bad_args', 'url: ws://, wss://, http:// or https://');
        // The secret is optional: a hub that was flashed with a secret of its own
        // uses the one in its firmware.
        if (secret !== undefined && typeof secret !== 'string') return no('bad_args', 'secret');
        this.relayUrl = url;
        return ok();
      }
      case 'access.relay.clear': {
        this.relayUrl = null;
        return ok();
      }
      case 'hub.reboot': {
        this.rebootCalls += 1;
        return ok();
      }
      case 'hub.factory_reset': {
        this.factoryResetCalls += 1;
        this.entities = [];
        this.rules = [];
        this.schedules = [];
        this.scenes = [];
        this.groups = [];
        this.resync();
        return ok();
      }
      case 'wifi.forget': {
        this.wifiForgetCalls += 1;
        return ok();
      }
      case 'device.list':
        // Nothing to do: the list is a snapshot section. Here so an app can ask
        // without guessing, as the firmware does.
        return ok();
      case 'device.revoke': {
        const { fingerprint: want } = args;
        if (typeof want !== 'string' || want === '') return no('bad_args', 'fingerprint');
        const i = this.allowedDevices.findIndex((d) => d.fingerprint === want);
        if (i < 0) return no('not_found', 'no such device');
        const [gone] = this.allowedDevices.splice(i, 1);
        this.allowedDeviceKeys.delete(gone!.key);
        // A device whose key is gone but whose socket stays open is not revoked.
        for (const other of this.clients) {
          if (other.deviceKey === gone!.key) other.ws.close();
          else if (other.authed) this.sendSnapshot(other.ws);
        }
        return ok();
      }
      case 'device.approve': {
        const { fingerprint: want, name } = args;
        if (typeof want !== 'string' || want === '') return no('bad_args', 'fingerprint');
        if (typeof name !== 'string' || nameProblem(name) !== null) return no('bad_args', 'name');
        // By fingerprint, never by key: the key comes out of the waiting
        // request, so approving can only ever let in the phone the hub is
        // already talking to.
        if (this.pending === null) return no('not_found', 'nothing is waiting');
        const key = fromHex(this.pending.key) ?? new Uint8Array(32);
        if (fingerprint(key) !== want) return no('not_found', 'nothing is waiting under that fingerprint');
        this.allowedDeviceKeys.add(this.pending.key);
        this.allowedDevices.push({
          name,
          fingerprint: want,
          kind: this.pending.kind,
          last_seen: 0,
          key: this.pending.key,
        });
        this.pending = null;
        for (const other of this.clients) {
          if (other.pending && other.noise !== undefined) {
            // The person just said yes; the phone in their hand should start
            // working, not have to be reconnected.
            other.pending = false;
            this.sendSnapshot(other.ws);
          } else if (other.authed) {
            // And everybody else sees the request go, the way the firmware does
            // it: the list of who is allowed and who is asking are both part of
            // the structure, so a change to either re-sends the snapshot.
            this.sendSnapshot(other.ws);
          }
        }
        return ok();
      }
      case 'device.ota': {
        const { entity, url, sha256 } = args;
        if (typeof entity !== 'number' || !Number.isInteger(entity)) return no('bad_args', 'entity');
        if (typeof url !== 'string' || !/^https?:\/\//.test(url)) return no('bad_args', 'url');
        if (typeof sha256 !== 'string' || !/^[0-9a-fA-F]{64}$/.test(sha256)) return no('bad_args', 'sha256');
        const e = this.entities.find((x) => x.id === entity);
        if (!e) return no('not_found', 'no such entity');
        if (e.chip !== 1) return no('bad_args', 'not a Zigbee device');
        if (this.deviceOtaRunning) return no('busy', 'an update is already running');
        this.deviceOtaRunning = true;
        this.deviceOtaCalls.push(entity);
        // Walk the phases the real hub reports, so the app's progress bar can be
        // exercised without a device.
        const steps: Array<[DeviceOtaPhase, number]> = [
          ['receiving', 0],
          ['verifying', 0],
          ['notifying', 0],
          ['transferring', 50],
          ['transferring', 100],
          ['done', 100],
        ];
        steps.forEach(([phase, percent], i) => {
          setTimeout(() => {
            this.broadcast({ type: 'device_ota', entity, phase, status: 'ok', percent });
            if (i === steps.length - 1) this.deviceOtaRunning = false;
          }, 40 * (i + 1));
        });
        return ok();
      }
      default:
        return no('unsupported', String(msg.op));
    }
  }

  private fireTimer(t: TimerEntry): void {
    const i = this.timers.indexOf(t);
    if (i >= 0) this.timers.splice(i, 1);
    if (t.scene !== undefined) {
      const sc = this.scenes.find((s) => s.name === t.scene);
      this.record({ kind: 'timer', ref: Math.max(i, 0), scene: t.scene });
      if (sc) this.applyScene(sc, 'timer');
    } else {
      const a = this.attrOf(t.entity, t.attr);
      if (a) {
        const to = t.action === 'toggle' ? !a.value : t.action === 'on';
        this.record({ kind: 'timer', ref: Math.max(i, 0), entity: t.entity, attr: t.attr, value: to });
        this.setValue(t.entity, t.attr, to);
      }
    }
    this.broadcast({ type: 'timers', timers: this.timerList() });
  }

  /** The remote behind an entity id, as the hub sees it: a button entity always has a row,
   *  even before anybody sets it up. */
  remote(id: unknown): Button | null {
    const e = this.entities.find((x) => x.id === id);
    if (!e || e.device !== 'button') return null;
    let b = this.buttons.find((x) => x.entity === e.id);
    if (b === undefined) {
      b = { entity: e.id, seen: [], bound_to: null, bound_group: null, bind_pending: false, gestures: [] };
      this.buttons.push(b);
    }
    return b;
  }

  private timerList(): Timer[] {
    return this.timers.map((t, index) => ({
      index,
      ...(t.scene !== undefined ? { scene: t.scene } : { entity: t.entity, attr: t.attr, action: t.action }),
      left_s: Math.max(0, Math.ceil((t.dueAt - Date.now()) / 1000)),
    }));
  }

  /** Same checks, in the same order and with the same codes, as the hub's core::app::rule_add. */
  private parseRule(a: Record<string, unknown>): Omit<Rule, 'index'> | { code: ErrorCode; message: string } {
    const bad = (code: ErrorCode, message: string) => ({ code, message });
    const when = a.when as Record<string, unknown> | undefined;
    const then = a.then as Record<string, unknown> | undefined;
    if (!when || !then) return bad('bad_args', 'when/then required');
    const ops = ['any', '==', '!=', '<', '<=', '>', '>='];
    const whenAttr = this.lookupAttr(when);
    if (typeof whenAttr === 'string') return bad(whenAttr === 'entity' ? 'not_found' : 'not_found', `when: no such ${whenAttr}`);
    if (typeof when.op !== 'string' || !ops.includes(when.op)) return bad('bad_args', 'when.op');
    if (when.op !== 'any' && !valueFits(whenAttr.vt, when.value)) return bad('bad_args', 'when.value does not fit the attribute');
    let thenOut: Rule['then'];
    if (then.scene !== undefined) {
      if (then.entity !== undefined || then.attr !== undefined || then.value !== undefined) return bad('bad_args', 'then: scene excludes entity/attr/value');
      if (typeof then.scene !== 'string' || !/^[a-z][a-z0-9_]{0,22}$/.test(then.scene)) return bad('bad_args', 'scene: a scene name');
      if (!this.scenes.some((s) => s.name === then.scene)) return bad('not_found', 'no such scene');
      thenOut = { scene: then.scene };
    } else {
      const thenAttr = this.lookupAttr(then);
      if (typeof thenAttr === 'string') return bad('not_found', `then: no such ${thenAttr}`);
      if (!thenAttr.flags.includes('w')) return bad('read_only', 'then: attribute is read-only');
      if (!valueFits(thenAttr.vt, then.value)) return bad('bad_args', 'then.value does not fit the attribute');
      thenOut = then as unknown as Rule['then'];
    }
    const rule: Omit<Rule, 'index'> = {
      when: when as unknown as Rule['when'],
      then: thenOut,
    };
    if (a.between !== undefined) {
      const b = a.between as Record<string, unknown>;
      if (!isTimePoint(b.from) || !isTimePoint(b.to) || b.from === b.to) return bad('bad_args', 'between');
      rule.between = { from: b.from as string, to: b.to as string };
    }
    if (a.and !== undefined) {
      const n = a.and as Record<string, unknown>;
      const andAttr = this.lookupAttr(n);
      if (typeof andAttr === 'string') return bad('not_found', `and: no such ${andAttr}`);
      if (typeof n.op !== 'string' || n.op === 'any' || !ops.includes(n.op)) return bad('bad_args', 'and.op');
      if (!valueFits(andAttr.vt, n.value)) return bad('bad_args', 'and.value does not fit the attribute');
      rule.and = n as unknown as NonNullable<Rule['and']>;
    }
    if (a.cooldown_s !== undefined) {
      const s = a.cooldown_s;
      if (typeof s !== 'number' || !Number.isInteger(s) || s < 1 || s > 65535) return bad('bad_args', 'cooldown_s');
      rule.cooldown_s = s;
    }
    return rule;
  }

  /** The attribute named by {entity, attr}, or which part of it does not exist. */
  private lookupAttr(o: Record<string, unknown>): Attr | 'entity' | 'attribute' {
    const e = this.entities.find((x) => x.id === o.entity);
    if (!e) return 'entity';
    return e.attrs.find((x) => x.id === o.attr) ?? 'attribute';
  }

  private parseSchedule(a: Record<string, unknown>): Omit<Schedule, 'index'> | { code: ErrorCode; message: string } {
    const bad = (code: ErrorCode, message: string) => ({ code, message });
    if (!isTimePoint(a.time)) return bad('bad_args', 'time');
    const names = ['sun', 'mon', 'tue', 'wed', 'thu', 'fri', 'sat'];
    let days = a.days as Days | undefined;
    let date: string | undefined;
    if (a.date !== undefined) {
      // A one-off: a real date, today (the mock's clock is UTC) or later, and no days.
      if (a.days !== undefined) return bad('bad_args', 'date and days exclude each other');
      const d = a.date;
      const real = typeof d === 'string' && /^\d{4}-\d{2}-\d{2}$/.test(d) && !Number.isNaN(Date.parse(d)) && new Date(d).toISOString().slice(0, 10) === d;
      if (!real || Number(d.slice(0, 4)) < 2000 || Number(d.slice(0, 4)) > 2099) return bad('bad_args', 'date: YYYY-MM-DD');
      if (d < new Date().toISOString().slice(0, 10)) return bad('bad_args', 'date is in the past');
      date = d;
    } else {
      const daysOk =
        days === 'daily' || days === 'weekdays' || days === 'weekends' ||
        (Array.isArray(days) && days.length > 0 && days.every((d) => names.includes(d)));
      if (!daysOk) return bad('bad_args', 'days');
    }
    const when = date !== undefined ? { days: 'once' as const, date } : { days: days as Days };
    if (a.scene !== undefined) {
      if (a.entity !== undefined || a.action !== undefined) return bad('bad_args', 'scene excludes entity/action');
      if (typeof a.scene !== 'string' || !/^[a-z][a-z0-9_]{0,22}$/.test(a.scene)) return bad('bad_args', 'scene: a scene name');
      if (!this.scenes.some((s) => s.name === a.scene)) return bad('not_found', 'no such scene');
      return { time: a.time as string, ...when, scene: a.scene };
    }
    if (a.action !== 'on' && a.action !== 'off' && a.action !== 'toggle') return bad('bad_args', 'action');
    const e = this.entities.find((x) => x.id === a.entity);
    if (!e) return bad('not_found', 'no such entity');
    const onoff = e.attrs.find((x) => x.name === 'on_off' && x.flags.includes('w'));
    if (!onoff) return bad('bad_args', 'entity has no on/off switch');
    return { time: a.time as string, ...when, entity: e.id, attr: onoff.id, action: a.action };
  }

  // ---- helpers ----------------------------------------------------------------

  /** Where the hub is, set with location.set; the mock's "sun" is a fixed 06:00-18:00 once it is known. */
  location: { lat: number; lon: number } | null = null;
  /** The network the mock "is on", the networks a scan sees (a secured one needs the password `goodpass1`), and what the app asked for. */
  wifi: HubInfo['wifi'] = { ssid: 'home', rssi: -58, ip: '192.168.0.202' };
  networks: WifiNetwork[] = [
    { ssid: 'home', rssi: -58, secure: true },
    { ssid: 'neighbour', rssi: -77, secure: true },
    { ssid: 'cafe', rssi: -64, secure: false },
  ];
  readonly wifiRequests: { ssid: string; password: string; kept: boolean }[] = [];
  /** What `setup.apply` asked for (the token is the one the hub accepts from then on; `key` is the phone's). */
  readonly setupRequests: { ssid: string; password: string; token: string; kept: boolean; key?: string }[] = [];
  private hubInfo(): HubInfo {
    return {
      name: this.opts.name, fw: 'mock', time: Math.floor(Date.now() / 1000), tz: 'UTC', synced: true,
      hub_key: toHex(this.channelPub),
      location: this.location,
      wifi: this.wifi,
      sun: this.location ? { rise: '06:00', set: '18:00' } : null,
    };
  }

  /** Set every action of the scene; an action whose device is gone or whose chip is silent is skipped. */
  private applyScene(sc: Scene, via: 'app' | 'timer' = 'app'): { sent: number; skipped: number } {
    let sent = 0;
    let skipped = 0;
    for (const a of sc.actions) {
      const e = this.entities.find((x) => x.id === a.entity);
      const at = e?.attrs.find((x) => x.id === a.attr);
      if (e && at && at.flags.includes('w') && this.chips.find((c) => c.id === e.chip)?.status === 'ready') {
        this.setValue(e.id, at.id, a.value);
        sent++;
      } else {
        skipped++;
      }
    }
    this.scenesApplied.push(sc.name);
    this.record({ kind: 'scene', what: via, ref: this.scenes.indexOf(sc) + 1, scene: sc.name });
    return { sent, skipped };
  }

  private attrOf(entity: number, attrId: number): Attr | undefined {
    return this.entities.find((e) => e.id === entity)?.attrs.find((a) => a.id === attrId);
  }
  private hasAttr(entity: unknown, attrId: unknown): boolean {
    return typeof entity === 'number' && typeof attrId === 'number' && this.attrOf(entity, attrId) !== undefined;
  }

  private armHello(c: ClientInfo): void {
    clearTimeout(c.helloTimer);
    c.helloTimer = setTimeout(() => {
      this.sendTo(c.ws, { type: 'error', code: 'unauthorized', message: 'hello timeout' });
      c.ws.close();
    }, this.opts.helloTimeoutMs);
  }

  private sendTo(ws: WebSocket, m: ServerMessage): void {
    if (ws.readyState !== ws.OPEN) return;
    const text = JSON.stringify(m);
    const c = [...this.clients].find((x) => x.ws === ws);
    if (c?.noise !== undefined && c.noise.done) {
      ws.send(c.noise.seal(new TextEncoder().encode(text)));
      return;
    }
    ws.send(text);
  }
  private broadcast(m: ServerMessage): void {
    for (const c of this.clients) if (c.authed && !c.setupOnly && !c.pending) this.sendTo(c.ws, m);
  }
}

function freshSecret(): Uint8Array {
  const u = x25519.utils as { randomSecretKey?: () => Uint8Array; randomPrivateKey?: () => Uint8Array };
  return (u.randomSecretKey ?? u.randomPrivateKey)!();
}

/** `ws` hands a binary frame over as a Buffer, or as a list of them. */
function toBytes(data: RawData): Uint8Array {
  if (Array.isArray(data)) return new Uint8Array(Buffer.concat(data));
  if (Buffer.isBuffer(data)) return new Uint8Array(data);
  return new Uint8Array(data as ArrayBuffer);
}

function isTimePoint(v: unknown): boolean {
  if (typeof v !== 'string') return false;
  if (/^([01]\d|2[0-3]):[0-5]\d$/.test(v)) return true;
  const m = /^(?:sunrise|sunset)(?:[+-](\d{1,3}))?$/.exec(v);
  return m !== null && (m[1] === undefined || Number(m[1]) <= 180);
}

function valueFits(vt: Attr['vt'], v: unknown): boolean {
  const int = (lo: number, hi: number) => typeof v === 'number' && Number.isInteger(v) && v >= lo && v <= hi;
  switch (vt) {
    case 'bool': return typeof v === 'boolean';
    case 'u8': case 'enum8': return int(0, 255);
    case 'i16': return int(-32768, 32767);
    case 'u16': return int(0, 65535);
    case 'u32': return int(0, 0xffffffff);
    case 'f32': return typeof v === 'number' && Number.isFinite(v);
    case 'xy': return Array.isArray(v) && v.length === 2 && v.every((n) => typeof n === 'number' && Number.isInteger(n) && n >= 0 && n <= 65535);
  }
}

function constantTimeEqual(a: string, b: string): boolean {
  let diff = a.length ^ b.length;
  const n = Math.max(a.length, b.length);
  for (let i = 0; i < n; i++) diff |= (a.charCodeAt(i) || 0) ^ (b.charCodeAt(i) || 0);
  return diff === 0;
}
