// HubClient: one connection to the hub (docs/app-protocol.md). Handles the
// handshake, keeps a HomeState up to date, correlates commands/requests with
// their replies and reconnects with back-off. No React, no Node-only APIs: the
// WebSocket constructor is injectable, and by default the platform's global one
// is used (React Native, browsers, Node >= 22).
import {
  type AckStatus,
  type ClientMessage,
  type ErrorCode,
  type HistoryPush,
  type ServerMessage,
  type Value,
  PROTOCOL_VERSION,
  parseServerMessage,
} from './messages';
import { type ConnectionStatus, type HomeState, initialState, markedStale, reduce, withStatus } from './store';

/** The subset of the standard WebSocket API this client uses. */
export interface SocketLike {
  onopen: ((ev: unknown) => void) | null;
  onmessage: ((ev: { data: unknown }) => void) | null;
  onclose: ((ev: unknown) => void) | null;
  onerror: ((ev: unknown) => void) | null;
  send(data: string): void;
  close(): void;
}
/**
 * Opens a socket to `url`. A factory that is given `opts.fingerprint` MUST either verify
 * the server certificate's SHA-256 against it before the socket reports `open` (so the
 * token is never sent to an unverified server), or throw PinUnsupportedError.
 */
export type SocketFactory = (url: string, opts: SocketOptions) => SocketLike;

/**
 * `fingerprint`: trust only this certificate. `learn`: accept whatever certificate the hub presents and report its
 * SHA-256 in the `open` event (`{ fingerprint }`) so the caller can remember it. Only the first-time setup uses
 * `learn`, over the hub's own password-protected access point; everything else pins. A factory that cannot do
 * it throws PinUnsupportedError.
 */
export interface SocketOptions {
  fingerprint?: string;
  learn?: boolean;
}

/** This platform's sockets cannot pin a certificate (browsers, stock React Native). */
export class PinUnsupportedError extends Error {
  constructor() {
    super('this platform cannot verify a certificate fingerprint');
    this.name = 'PinUnsupportedError';
  }
}

/** Pass to onerror when the server's certificate is not the pinned one. */
export interface PinMismatchEvent {
  pinMismatch: true;
  seen?: string;
}

export interface HubClientOptions {
  /** `wss://host:8443/ws` (or `ws://host:8080/ws` for development). */
  url: string;
  token: string;
  /** Sent in `hello`, for the hub's log. */
  clientName?: string;
  socketFactory?: SocketFactory;
  /** SHA-256 fingerprint of the hub's certificate to trust (for self-signed hubs on wss://). */
  pinnedFingerprint?: string;
  /** Reconnect after a drop (default true). */
  reconnect?: boolean;
  backoffMs?: { min: number; max: number };
  /** How long to wait for a reply to a cmd/req (default 15 s). */
  requestTimeoutMs?: number;
  /**
   * Treat the connection as dead after this long without a single message (default 35 s; 0 = never). The
   * hub sends something at least every 10 s (chip telemetry), so silence means the link is gone even though
   * the socket still looks open — typical when the hub's Wi-Fi blinks or a phone changes network. The client
   * then reconnects instead of waiting for a send to fail.
   */
  staleAfterMs?: number;
}

/** A failure reported by the hub, or by the connection itself. */
export class HubError extends Error {
  constructor(
    readonly code: ErrorCode | 'disconnected' | 'timeout' | 'closed',
    message?: string,
  ) {
    super(message ?? code);
    this.name = 'HubError';
  }
}

interface Pending {
  kind: 'cmd' | 'req';
  resolve: (v: never) => void;
  reject: (e: HubError) => void;
  timer: ReturnType<typeof setTimeout>;
}

type Listener = () => void;

export class HubClient {
  private state: HomeState = initialState;
  private listeners = new Set<Listener>();
  private historyListeners = new Set<(push: HistoryPush) => void>();
  private socket: SocketLike | null = null;
  private pending = new Map<number, Pending>();
  private nextId = 1;
  private attempt = 0;
  private retryTimer: ReturnType<typeof setTimeout> | null = null;
  private stopped = false;
  private lastRx = 0;
  private staleTimer: ReturnType<typeof setInterval> | null = null;
  /** The hub has sent a snapshot: its word is the last one, the cache is history. */
  private live = false;
  /** The connection lives on in someone else's hands: it must not be closed with us. */
  private handedOver = false;
  private readonly opts: Required<Omit<HubClientOptions, 'socketFactory'>> & { socketFactory: SocketFactory };

  constructor(options: HubClientOptions) {
    // `??` rather than a spread: an explicit `undefined` must not erase a default.
    this.opts = {
      url: options.url,
      token: options.token,
      clientName: options.clientName ?? 'keystone-app',
      reconnect: options.reconnect ?? true,
      backoffMs: options.backoffMs ?? { min: 500, max: 10_000 },
      requestTimeoutMs: options.requestTimeoutMs ?? 15_000,
      staleAfterMs: options.staleAfterMs ?? 35_000,
      socketFactory: options.socketFactory ?? defaultSocketFactory,
      pinnedFingerprint: options.pinnedFingerprint ?? '',
    };
  }

  // ---- state (works with React's useSyncExternalStore) ------------------------

  getSnapshot = (): HomeState => this.state;

  subscribe = (fn: Listener): (() => void) => {
    this.listeners.add(fn);
    return () => this.listeners.delete(fn);
  };

  /** New hub events as they happen (a hub that does not push never calls this). Not part of the home state. */
  subscribeHistory = (fn: (push: HistoryPush) => void): (() => void) => {
    this.historyListeners.add(fn);
    return () => this.historyListeners.delete(fn);
  };

  /**
   * Show what the app already knows (the state it kept from last time) until the hub
   * says otherwise. Nothing happens once the hub has spoken: its word is the last one.
   */
  hydrate(state: HomeState): void {
    if (this.live) return;
    this.set({ ...state, status: this.state.status, error: this.state.error });
  }

  /**
   * The connection is not ours to close any more: it was handed to someone else
   * (the Connect screen gives its client to the app). It stays open after we go away.
   */
  handOver(): void {
    this.handedOver = true;
  }

  /** True after `handOver()`. */
  get isHandedOver(): boolean {
    return this.handedOver;
  }

  private set(next: HomeState): void {
    if (next === this.state) return;
    this.state = next;
    for (const fn of [...this.listeners]) fn();
  }

  // ---- lifecycle --------------------------------------------------------------

  connect(): void {
    this.stopped = false; // an explicit connect() after close() starts over
    if (this.socket) return;
    this.clearRetry();
    this.set(withStatus(this.state, this.attempt === 0 ? 'connecting' : 'reconnecting', this.state.error));
    let sock: SocketLike;
    try {
      sock = this.opts.socketFactory(this.opts.url, this.opts.pinnedFingerprint ? { fingerprint: this.opts.pinnedFingerprint } : {});
    } catch (e) {
      if (e instanceof PinUnsupportedError) {
        this.fatal('untrusted', 'pin_unsupported');
        return;
      }
      this.scheduleRetry();
      return;
    }
    this.socket = sock;
    this.lastRx = Date.now();
    this.startStaleWatch(sock);
    sock.onopen = () => {
      if (this.socket !== sock) return;
      this.lastRx = Date.now();
      this.set(withStatus(this.state, 'authenticating', this.state.error));
      this.send({ type: 'hello', v: PROTOCOL_VERSION, token: this.opts.token, client: this.opts.clientName });
    };
    sock.onmessage = (ev) => {
      if (this.socket !== sock || typeof ev.data !== 'string') return;
      this.lastRx = Date.now();
      const msg = parseServerMessage(ev.data);
      if (msg) this.handle(msg);
    };
    sock.onerror = (ev) => {
      // A certificate that is not the pinned one is final: retrying cannot make it right.
      if (this.socket === sock && (ev as Partial<PinMismatchEvent> | null)?.pinMismatch === true) {
        this.fatal('untrusted', 'certificate_mismatch');
        try {
          sock.close();
        } catch {
          /* already closed */
        }
      }
    };
    sock.onclose = () => this.socketClosed(sock);
  }

  /** The socket is gone (it said so, or it went silent): fail what was waiting and reconnect.
   * What we know stays on screen — it is the last known state, not the live one. */
  private socketClosed(sock: SocketLike): void {
    if (this.socket !== sock) return;
    this.socket = null;
    this.stopStaleWatch();
    this.failPending(new HubError('disconnected'));
    const s = this.state.status;
    if (this.stopped || s === 'unauthorized' || s === 'incompatible' || s === 'untrusted') return;
    this.set(withStatus(markedStale(this.state, Date.now()), 'reconnecting', this.state.error));
    this.scheduleRetry();
  }

  private startStaleWatch(sock: SocketLike): void {
    this.stopStaleWatch();
    const limit = this.opts.staleAfterMs;
    if (limit <= 0) return;
    const timer = setInterval(() => {
      if (this.socket !== sock || Date.now() - this.lastRx < limit) return;
      // Half-open: no close event will come, so do what a close would, then try to close it.
      this.socketClosed(sock);
      try {
        sock.close();
      } catch {
        /* already gone */
      }
    }, Math.max(50, Math.floor(limit / 4)));
    (timer as { unref?: () => void }).unref?.();
    this.staleTimer = timer;
  }

  private stopStaleWatch(): void {
    if (this.staleTimer) clearInterval(this.staleTimer);
    this.staleTimer = null;
  }

  /** Stop for good: no further reconnects. Pending requests fail with `closed`.
   * What we know stays on screen — the app may still show the last known state. */
  close(): void {
    this.stopped = true;
    this.clearRetry();
    this.stopStaleWatch();
    const sock = this.socket;
    this.socket = null;
    this.failPending(new HubError('closed'));
    this.set(withStatus(markedStale(this.state, Date.now()), 'closed'));
    try {
      sock?.close();
    } catch {
      /* already closed */
    }
  }

  // ---- requests ---------------------------------------------------------------

  /** Set an attribute. Resolves with the chip's CMD_ACK status (or rejects on a protocol error). */
  cmd(entity: number, attr: number, value: Value): Promise<AckStatus> {
    return this.retryOnBusy(() =>
      this.request<AckStatus>('cmd', (id) => ({ type: 'cmd', id, entity, attr, value })),
    );
  }

  /** Management request (`automation.add`, `name.set`, …). Resolves with `result` (or `{}`). */
  req(op: string, args?: Record<string, unknown>): Promise<Record<string, unknown>> {
    return this.retryOnBusy(() =>
      this.request<Record<string, unknown>>('req', (id) => ({ type: 'req', id, op, ...(args ? { args } : {}) })),
    );
  }

  /**
   * The hub's main-loop queue is small, and a burst of requests at reconnect can get
   * one `internal: busy, retry` back: that is the server literally asking us to retry.
   * One silent retry with a short pause turns the burst into something the person
   * never sees. More than one retry means the queue is wedged, so the error flows.
   */
  private async retryOnBusy<T>(fn: () => Promise<T>): Promise<T> {
    try {
      return await fn();
    } catch (e) {
      if (e instanceof HubError && e.code === 'internal' && /^busy/i.test(e.message)) {
        await new Promise((r) => setTimeout(r, 400));
        return fn();
      }
      throw e;
    }
  }

  /**
   * Push a vendor firmware file (.ota) to a Zigbee device. The hub downloads the file,
   * checks it against the SHA-256 and hands it to the coordinator, which serves it to the
   * device. Resolves when the hub accepted the job; the progress comes as `device_ota` events.
   */
  deviceOta(entity: number, url: string, sha256: string): Promise<Record<string, unknown>> {
    return this.request<Record<string, unknown>>('req', (id) => ({
      type: 'req',
      id,
      op: 'device.ota',
      args: { entity, url, sha256 },
    }));
  }

  private request<T>(kind: Pending['kind'], build: (id: number) => ClientMessage): Promise<T> {
    if (this.state.status !== 'ready' || !this.socket) {
      return Promise.reject(new HubError('disconnected', 'not connected'));
    }
    const id = this.nextId;
    this.nextId = this.nextId >= 0x7fffffff ? 1 : this.nextId + 1;
    return new Promise<T>((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new HubError('timeout'));
      }, this.opts.requestTimeoutMs);
      this.pending.set(id, { kind, resolve: resolve as (v: never) => void, reject, timer });
      this.send(build(id));
    });
  }

  private settle(id: number, fn: (p: Pending) => void): void {
    const p = this.pending.get(id);
    if (!p) return;
    clearTimeout(p.timer);
    this.pending.delete(id);
    fn(p);
  }

  private failPending(err: HubError): void {
    for (const [id, p] of this.pending) {
      clearTimeout(p.timer);
      this.pending.delete(id);
      p.reject(err);
    }
  }

  // ---- incoming ---------------------------------------------------------------

  private handle(m: ServerMessage): void {
    switch (m.type) {
      case 'accepted':
        return; // the command is on its way; its `ack` settles the promise
      case 'ack':
        this.settle(m.id, (p) => p.resolve(m.status as never));
        return;
      case 'res':
        this.settle(m.id, (p) =>
          m.ok ? p.resolve((m.result ?? {}) as never) : p.reject(new HubError(m.code, m.message)),
        );
        return;
      case 'error':
        if (m.id !== undefined) {
          this.settle(m.id, (p) => p.reject(new HubError(m.code, m.message)));
          return;
        }
        this.connectionError(m.code);
        return;
      case 'snapshot':
        this.live = true;
        this.set(reduce(this.state, m));
        if (this.state.status === 'ready') this.attempt = 0; // handshake fully done
        return;
      case 'history':
        for (const fn of [...this.historyListeners]) fn(m);
        return;
      default:
        this.set(reduce(this.state, m));
    }
  }

  private fatal(status: ConnectionStatus, error: string): void {
    this.stopped = true;
    this.set(withStatus(markedStale(this.state, Date.now()), status, error));
  }

  /** A hub-level error with no request id: handshake refusals and the like. */
  private connectionError(code: ErrorCode): void {
    let status: ConnectionStatus | null = null;
    if (code === 'unauthorized') status = 'unauthorized';
    else if (code === 'version') status = 'incompatible';
    if (status) {
      this.stopped = true; // retrying with the same token / version cannot help
      this.set(withStatus(this.state, status, code));
    } else {
      this.set(withStatus(this.state, this.state.status, code)); // e.g. busy: onclose retries
    }
  }

  // ---- plumbing ---------------------------------------------------------------

  private send(m: ClientMessage): void {
    try {
      this.socket?.send(JSON.stringify(m));
    } catch {
      /* the close handler deals with a dead socket */
    }
  }

  private scheduleRetry(): void {
    if (this.stopped || !this.opts.reconnect) return;
    const { min, max } = this.opts.backoffMs;
    const base = Math.min(max, min * 2 ** this.attempt);
    const delay = Math.round(base * (0.8 + Math.random() * 0.4));
    this.attempt += 1;
    this.retryTimer = setTimeout(() => {
      this.retryTimer = null;
      this.connect();
    }, delay);
  }

  private clearRetry(): void {
    if (this.retryTimer) clearTimeout(this.retryTimer);
    this.retryTimer = null;
  }
}

export function defaultSocketFactory(url: string, opts: SocketOptions): SocketLike {
  // The platform WebSocket (browser, React Native) exposes no TLS details, so a pin
  // cannot be checked, nor a certificate learned. Pretending otherwise would be false assurance: refuse instead.
  if (opts.fingerprint || opts.learn) throw new PinUnsupportedError();
  const WS = (globalThis as { WebSocket?: new (url: string) => SocketLike }).WebSocket;
  if (!WS) throw new Error('no global WebSocket; pass socketFactory');
  return new WS(url);
}
