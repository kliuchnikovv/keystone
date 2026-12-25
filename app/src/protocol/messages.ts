// Wire types of the hub <-> app protocol. Source of truth: ../../../docs/app-protocol.md.
// Pure types, no runtime dependencies, so the same file works in React Native, the
// browser and Node.

export const PROTOCOL_VERSION = 1;
export const MAX_FRAME_BYTES = 4096;

/** JSON-native attribute value; `null` = never reported. `xy` is `[x, y]`. */
export type Value = boolean | number | [number, number] | null;
export type ValueType = 'bool' | 'u8' | 'i16' | 'u16' | 'u32' | 'f32' | 'xy' | 'enum8';
export type AttrFlag = 'r' | 'w' | 'rep';

export interface Attr {
  id: number;
  name: string;
  vt: ValueType;
  flags: AttrFlag[];
  value: Value;
}

export interface Entity {
  id: number;
  /** User-set name, or null. */
  name: string | null;
  /** The room the person put the device in, or null. */
  room: string | null;
  /** What the person says the device is for ("kettle", "garland"), or null. A slug
   * the hub stores as it came: a build with no glyph for it falls back to the
   * icon of the device type. */
  icon?: string | null;
  chip: number;
  device: string;
  attrs: Attr[];
}

export type ChipStatus = 'ready' | 'silent' | 'seen';

export interface ChipTelemetry {
  heap?: number;
  uptime_s?: number;
  tx_frames?: number;
  crc_errors?: number;
}

export interface Chip {
  id: number;
  label: string;
  status: ChipStatus;
  boot_id: number;
  reboots: number;
  telemetry: ChipTelemetry;
}

export interface HubInfo {
  name: string;
  fw: string;
  /** Unix seconds. */
  time: number;
  tz: string;
  synced: boolean;
  /** Where the hub is (degrees), for sunrise/sunset; null until set. */
  location?: { lat: number; lon: number } | null;
  /** The network the hub is on (never its password); null while it is not connected. */
  wifi?: { ssid: string; rssi: number; ip: string } | null;
  /** Today's sunrise and sunset, local "HH:MM"; null when unknown (no location, clock not synced, polar day/night). */
  sun?: { rise: string; set: string } | null;
  /**
   * The hub's Noise channel key, 64 hex characters (§3.0). Absent on a hub
   * that has none. A phone must learn this to connect at all, and it learns it
   * here or at setup — never from whoever answers the socket, because a client
   * that accepts any key it is handed cannot tell the hub from somebody
   * standing in front of it.
   */
  hub_key?: string;
}

export type CmpOp = 'any' | '==' | '!=' | '<' | '<=' | '>' | '>=';

export interface Rule {
  index: number;
  when: { entity: number; attr: number; op: CmpOp; value?: Value };
  then: { entity: number; attr: number; value: Value } | { scene: string };
  between?: { from: string; to: string };
  and?: { entity: number; attr: number; op: Exclude<CmpOp, 'any'>; value: Value };
  cooldown_s?: number;
}

export type Weekday = 'sun' | 'mon' | 'tue' | 'wed' | 'thu' | 'fri' | 'sat';
export type Days = 'daily' | 'weekdays' | 'weekends' | Weekday[];
export type Action = 'on' | 'off' | 'toggle';

/** One step of a scene: set this attribute to this value. */
export interface SceneAction {
  entity: number;
  attr: number;
  value: Value;
}

export type GestureName = 'on' | 'off' | 'press' | 'up' | 'down' | 'hold' | 'double' | 'triple';
export type ButtonOp = 'none' | 'set' | 'toggle' | 'dim_up' | 'dim_down' | 'scene';

/** One function of one key, as it travels and as the hub stores it. */
export interface ButtonFunction {
  op: ButtonOp;
  /** The device, for every op but `scene` and `none`. */
  target?: number;
  /** For `set`. */
  value?: Value;
  /** For `scene`. */
  scene?: string;
  /** For `toggle` and `set` when the key switches a whole group, instead of `target`. */
  group?: number;
}

export interface ButtonGesture extends ButtonFunction {
  gesture: GestureName;
}

/** A remote control: which of its keys the hub has heard (`seen`), what each key does, and
 *  whether it is bound straight to a device. Remotes arrive with the snapshot. */
export interface Button {
  entity: number;
  seen: GestureName[];
  bound_to: number | null;
  /** Bound straight to a whole group instead of one device: the radio switches every member,
   *  so one key still works with the hub down. Null unless the remote is bound to a group. */
  bound_group: number | null;
  /** The hub has told the chip to bind and the chip is waiting for the remote to wake up. */
  bind_pending: boolean;
  gestures: ButtonGesture[];
}

/** Several devices switched as one (`group.*`). A group a person made is `visible` and belongs in
 *  its room's grid, standing for its members; one that belongs to a remote's key is invisible and
 *  has an empty name. Groups arrive with the snapshot. */
export interface Group {
  id: number;
  name: string;
  room: string | null;
  /** What the group is — the same purpose slug a device carries, or null when nobody said. */
  icon?: string | null;
  visible: boolean;
  members: number[];
}

/** A named group of actions applied together (`scene.apply`). Scenes arrive with the snapshot. */
export interface Scene {
  name: string;
  actions: SceneAction[];
}

/** What a schedule or timer does: switch one device (`entity`, `attr`, `action`) or apply a scene (`scene`). */
export interface Schedule {
  index: number;
  time: string;
  /** `once` is a one-off: it runs on `date` (YYYY-MM-DD, the hub's local day) and then removes itself. */
  days: Days | 'once';
  date?: string;
  entity?: number;
  attr?: number;
  action?: Action;
  scene?: string;
}

export interface Timer {
  index: number;
  entity?: number;
  attr?: number;
  action?: Action;
  scene?: string;
  left_s: number;
}

// ---- client -> hub ---------------------------------------------------------

export interface Hello {
  type: 'hello';
  v: number;
  /**
   * Optional: a client on a sealed channel sends no token. The handshake has
   * already proved which device it is, against a key the hub holds, and a
   * token on top would be one more secret in flight for nothing.
   */
  token?: string;
  client?: string;
}
export interface Cmd {
  type: 'cmd';
  id: number;
  entity: number;
  attr: number;
  value: Value;
}
export interface Req {
  type: 'req';
  id: number;
  op: string;
  args?: Record<string, unknown>;
}
export type ClientMessage = Hello | Cmd | Req;

// ---- hub -> client ---------------------------------------------------------

export type ErrorCode =
  | 'unauthorized'
  | 'version'
  | 'busy'
  | 'bad_json'
  | 'too_large'
  | 'unsupported'
  | 'bad_args'
  | 'not_found'
  | 'read_only'
  | 'table_full'
  | 'internal';

export type AckStatus = 'ok' | 'fail' | 'unreachable' | 'unsupported' | 'timeout';

export interface Welcome {
  type: 'welcome';
  v: number;
  hub: HubInfo;
  /** The client got in with the hub's setup code: it gets no snapshot and may only scan and `setup.apply`. */
  setup?: boolean;
  /**
   * The hub knows which phone this is but has not been told to let it in. It
   * gets this welcome and nothing else until somebody inside says yes. Without
   * the flag the phone could not tell waiting from broken.
   */
  pending?: boolean;
}

/** Somebody is asking to be let in. Goes to every allowed client. */
export interface DevicePendingEvent {
  type: 'device_pending';
  fingerprint: string;
  kind: 'phone' | 'browser';
}
/**
 * The snapshot may be split into parts that each fit one frame. Part 0 resets the
 * client's lists, every part appends the items it carries, and the part with
 * `last: true` completes it. A single-frame snapshot is `part: 0, last: true`
 * (both fields may then be omitted). Sections absent from a part carry nothing.
 */
export interface Snapshot {
  type: 'snapshot';
  part?: number;
  last?: boolean;
  entities?: Entity[];
  chips?: Chip[];
  rules?: Rule[];
  schedules?: Schedule[];
  timers?: Timer[];
  scenes?: Scene[];
  buttons?: Button[];
  groups?: Group[];
  devices?: AllowedDevice[];
  /**
   * The phone waiting to be let in, at most one. In the snapshot as well as in
   * the event, so a client that connects after the knock can still say yes.
   */
  pending?: PendingDevice[];
}

/** A phone that has asked to be let in and is waiting for a yes. */
export interface PendingDevice {
  fingerprint: string;
  kind: 'phone' | 'browser';
}

/**
 * A device allowed to control this home (docs/app-protocol.md). The public key
 * itself never leaves the hub — the fingerprint is what a person reads, and it
 * is also how the app recognises itself in this list: it holds its own key and
 * derives the same fingerprint from it.
 */
export interface AllowedDevice {
  name: string;
  fingerprint: string;
  kind: 'phone' | 'browser';
  /** Hub uptime seconds when it last spoke; 0 = never since this boot. */
  last_seen: number;
}

export interface StateEvent {
  type: 'state';
  entity: number;
  attr: number;
  value: Value;
}
/** `add` is an upsert: it also carries a renamed or re-declared entity. */
export type EntityEvent =
  | { type: 'entity'; op: 'add'; entity: Entity }
  | { type: 'entity'; op: 'remove'; id: number };
export interface ChipEvent extends Omit<Chip, 'label'> {
  type: 'chip';
  label?: string;
}
export interface RulesEvent {
  type: 'rules';
  rules: Rule[];
}
export interface SchedulesEvent {
  type: 'schedules';
  schedules: Schedule[];
}
export interface TimersEvent {
  type: 'timers';
  timers: Timer[];
}

/** How the attempt to add a Matter device stands (the hub's Matter chip does the work). */
export type MatterState = 'idle' | 'scanning' | 'commissioning' | 'adding' | 'done' | 'failed';
export type MatterCode =
  | 'ok'
  | 'no_device'
  | 'bad_payload'
  | 'no_setup_hash'
  | 'busy'
  | 'unsupported'
  | 'timeout'
  | 'failed';
/**
 * The commissioning window the hub opened for another controller (Apple Home,
 * Google Home, …).  The window is opened by the hub's Matter co-processor,
 * which reads the device's own setup code out of CHIP — so the code arrives
 * a moment after the request, in this part of the `matter` push.
 */
export interface MatterShare {
  /** The manual pairing code to type ("3497-0112-332"). */
  code: string;
  /** The "MT:…" payload a controller scans; empty when the hub sent none. */
  qr: string;
  /** When the window closes (unix seconds, 0 when the hub does not know). */
  expires_at: number;
}
export interface MatterEvent {
  type: 'matter';
  state: MatterState;
  /** The device the hub produced (0 while there is none yet). */
  entity: number;
  code: MatterCode;
  message: string;
  /** The open commissioning window, when there is one. */
  share?: MatterShare;
}
/** The hub's own facts changed (location, today's sun): the whole object again. */
export interface WifiNetwork {
  ssid: string;
  rssi: number;
  secure: boolean;
}

/** What kinds of things the hub records (`history`). A newer hub may send a kind this app does not know. */
export type HistoryKind =
  | 'boot' // the hub (re)started: `what` = why
  | 'state' // an attribute changed
  | 'command' // the hub sent a command
  | 'command_failed' // …and it was not carried out: `what` = ack status
  | 'rule' // a rule fired: `ref` = its slot
  | 'schedule'
  | 'timer'
  | 'scene' // a scene was applied: `what` = via, `ref` = id, `scene` = name (if it still exists)
  | 'chip' // a co-processor changed health: `what`, `ref` = chip id, `value` = seconds or reboot count
  | 'reconcile' // desired state vs reality: `what` = corrected | adopted
  | 'pairing'; // `what` = opened | unpair | identify

/** One recorded event, as it arrives: `age` is seconds before the reply. */
export interface HistoryEvent {
  seq: number;
  age: number;
  kind: HistoryKind | string;
  what?: string;
  entity?: number;
  attr?: number;
  ref?: number;
  value?: Value;
  scene?: string;
}

/** A page of the hub's event ring, newest first. `now` is the hub's wall clock (0 = not synced). */
export interface HistoryPage {
  now: number;
  latest: number;
  oldest: number;
  /** Events older than the last one here exist (for the same device filter). */
  more: boolean;
  events: HistoryEvent[];
}

/** New events pushed as they happen (`type: 'history'`), newest first, the shape of a `history` result's events. */
export interface HistoryPush {
  type: 'history';
  now: number;
  latest: number;
  events: HistoryEvent[];
}

export interface HubEvent {
  type: 'hub';
  hub: HubInfo;
}
export interface TimeEvent {
  type: 'time';
  time: number;
  tz: string;
  synced: boolean;
}

/** Where a firmware session is: the hub pushes the vendor .ota file to the device in these steps. */
export type DeviceOtaPhase =
  | 'idle'
  | 'receiving' // the coordinator is taking the .ota file from the hub
  | 'verifying' // the coordinator checks the file (sha256, CRC32, header)
  | 'notifying' // the coordinator tells the device that an update is there
  | 'transferring' // the image travels to the device over Zigbee
  | 'done'
  | 'failed';

/** How a firmware session is going (or why it stopped). */
export type DeviceOtaStatus =
  | 'ok'
  | 'busy'
  | 'too_large'
  | 'bad_checksum'
  | 'bad_format'
  | 'unsupported'
  | 'timeout'
  | 'mismatch'
  | 'aborted';

/** What the hub knows about one device's firmware session. */
export interface DeviceOtaSession {
  phase: DeviceOtaPhase;
  status: DeviceOtaStatus;
  /** 0..100. */
  percent: number;
}

/** The hub pushes this whenever the phase changes or the progress moves. */
export interface DeviceOtaEvent extends DeviceOtaSession {
  type: 'device_ota';
  entity: number;
}

export interface Accepted {
  type: 'accepted';
  id: number;
  seq: number;
}
export interface Ack {
  type: 'ack';
  id: number;
  status: AckStatus;
}
export type Res =
  | { type: 'res'; id: number; ok: true; result?: Record<string, unknown> }
  | { type: 'res'; id: number; ok: false; code: ErrorCode; message?: string };
export interface ErrorMsg {
  type: 'error';
  id?: number;
  code: ErrorCode;
  message?: string;
}

export type ServerMessage =
  | Welcome
  | DevicePendingEvent
  | Snapshot
  | StateEvent
  | EntityEvent
  | ChipEvent
  | RulesEvent
  | SchedulesEvent
  | TimersEvent
  | MatterEvent
  | TimeEvent
  | HubEvent
  | HistoryPush
  | DeviceOtaEvent
  | Accepted
  | Ack
  | Res
  | ErrorMsg;

/** Parse one text frame. Returns null for anything that is not a typed JSON object. */
export function parseServerMessage(text: string): ServerMessage | null {
  let v: unknown;
  try {
    v = JSON.parse(text);
  } catch {
    return null;
  }
  if (typeof v !== 'object' || v === null || Array.isArray(v)) return null;
  const type = (v as { type?: unknown }).type;
  if (typeof type !== 'string') return null;
  return v as ServerMessage;
}
