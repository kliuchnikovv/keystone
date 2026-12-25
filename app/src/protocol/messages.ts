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
}

export type CmpOp = 'any' | '==' | '!=' | '<' | '<=' | '>' | '>=';

/** Which table the hub keeps an automation in. The person never picks one: a `when`
 *  makes it a rule, a `time` makes it a schedule, and neither makes it a timer. */
export type AutomationKind = 'rule' | 'schedule' | 'timer';

/** One step: a device attribute, a scene by name, or a group by id. `after` is the
 *  step's own wait in seconds, absent when it happens at once. */
export interface AutomationAction {
  entity?: number;
  attr?: number;
  value?: Value;
  scene?: string;
  group?: number;
  /** How a group step switches: on, off or toggle. */
  action?: Action;
  after?: number;
}

/** One automation, whichever table holds it. `id` never moves and is never handed out
 *  twice, so the app can edit, switch and delete by it. */
export interface Automation {
  id: number;
  kind: AutomationKind;
  name: string | null;
  /** Absent on a timer: a timer runs once, so it has no switch. */
  enabled?: boolean;
  then: AutomationAction[];
  /** A rule's trigger. */
  when?: { entity: number; attr: number; op: CmpOp; value?: Value };
  between?: { from: string; to: string };
  and?: { entity: number; attr: number; op: Exclude<CmpOp, 'any'>; value: Value };
  cooldown_s?: number;
  /** A schedule's time of day and days; `once` runs on `date` and removes itself. */
  time?: string;
  days?: Days | 'once';
  date?: string;
  /** A timer's countdown. */
  left_s?: number;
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


// ---- client -> hub ---------------------------------------------------------

export interface Hello {
  type: 'hello';
  v: number;
  token: string;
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
  automations?: Automation[];
  scenes?: Scene[];
  buttons?: Button[];
  groups?: Group[];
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
export interface AutomationsEvent {
  type: 'automations';
  automations: Automation[];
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
  | Snapshot
  | StateEvent
  | EntityEvent
  | ChipEvent
  | AutomationsEvent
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
