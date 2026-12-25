// What the client knows about the home, and the pure function that updates it from
// hub messages. Immutable: every change returns a new object (cheap structural
// sharing), so it plugs straight into React's useSyncExternalStore.
import type { AllowedDevice, PendingDevice, Button, Chip, DeviceOtaSession, Entity, Group, HubInfo, MatterEvent, Rule, Scene, Schedule, ServerMessage, Timer } from './messages';

export type ConnectionStatus =
  | 'idle' // not started
  | 'connecting'
  | 'authenticating' // socket open, waiting for welcome + snapshot
  | 'ready'
  | 'reconnecting' // dropped, will retry
  | 'unauthorized' // wrong token: fatal, no retry
  | 'incompatible' // protocol version mismatch: fatal
  | 'untrusted' // the hub's certificate is not the pinned one (or pinning is impossible here): fatal
  // The hub knows which phone this is but has not been told to let it in. Not
  // an error and not retried: the channel stays open and the hub will say so
  // the moment somebody inside approves it.
  | 'pending'
  | 'closed'; // close() was called

export interface HomeState {
  status: ConnectionStatus;
  /** Last error code worth showing (e.g. "busy"), cleared on `ready`. */
  error: string | null;
  /** True while the data on screen is the last known state, not what the hub says right now. */
  stale: boolean;
  /** When the data on screen was last known to be true (epoch ms); null while it is live. */
  savedAt: number | null;
  hub: HubInfo | null;
  entities: Entity[];
  chips: Chip[];
  rules: Rule[];
  schedules: Schedule[];
  timers: Timer[];
  scenes: Scene[];
  groups: Group[];
  buttons: Button[];
  /** Who is allowed to control this home. */
  allowedDevices: AllowedDevice[];
  /** Phones asking to be let in — at most one, as the hub keeps one request. */
  pendingDevices: PendingDevice[];
  deviceOta: Record<number, DeviceOtaSession>;
  matter: MatterEvent | null;
}

export const initialState: HomeState = {
  status: 'idle',
  error: null,
  stale: false,
  savedAt: null,
  hub: null,
  entities: [],
  chips: [],
  rules: [],
  schedules: [],
  timers: [],
  scenes: [],
  groups: [],
  buttons: [],
  allowedDevices: [],
  pendingDevices: [],
  deviceOta: {},
  matter: null,
};

export function withStatus(s: HomeState, status: ConnectionStatus, error: string | null = null): HomeState {
  if (s.status === status && s.error === error) return s;
  return { ...s, status, error };
}

/** Forget what a previous connection knew (a new snapshot replaces it anyway). */
export function cleared(s: HomeState): HomeState {
  return { ...initialState, status: s.status, error: s.error };
}

/**
 * The link is gone: keep what we know — the devices, their names, the last values —
 * and say that it is not live any more.
 */
export function markedStale(s: HomeState, at: number): HomeState {
  if (s.stale && s.savedAt !== null) return s;
  return { ...s, stale: true, savedAt: at };
}

/**
 * Keep the last known read-only sensor readings when the hub re-declares an
 * entity with `value: null` (e.g. after a reboot while a sleepy sensor has not
 * reported yet). Writable actuator values are never carried over.
 */
function mergePreviousReadings(incoming: Entity, previous: Entity | undefined): Entity {
  if (!previous) return incoming;
  let changed = false;
  const attrs = incoming.attrs.map((a) => {
    if (a.flags.includes('w') || a.value !== null) return a;
    const prev = previous.attrs.find((p) => p.id === a.id && p.vt === a.vt);
    if (!prev || prev.value === null) return a;
    changed = true;
    return { ...a, value: prev.value };
  });
  return changed ? { ...incoming, attrs } : incoming;
}

/** Apply one hub message. Messages that carry no state (acks, errors) return `s`. */
export function reduce(s: HomeState, m: ServerMessage): HomeState {
  switch (m.type) {
    case 'welcome':
      // A welcome that says "pending" is the end of the conversation for now:
      // no snapshot is coming, so the status has to settle here or the app sits
      // in 'authenticating' forever with nothing to show the person.
      return m.pending === true
        ? { ...s, hub: m.hub, status: 'pending', error: null }
        : { ...s, hub: m.hub };
    case 'device_pending':
      // Somebody is knocking. Kept in state so the screen can offer the yes;
      // the snapshot carries the same thing for a client that arrives later.
      return { ...s, pendingDevices: [{ fingerprint: m.fingerprint, kind: m.kind }] };
    case 'snapshot': {
      // Part 0 starts over; every part appends; the last one makes the state ready.
      const base = (m.part ?? 0) === 0 ? initialState : s;
      const prevById = new Map(s.entities.map((e) => [e.id, e]));
      const incoming = (m.entities ?? []).map((e) => mergePreviousReadings(e, prevById.get(e.id)));
      const next: HomeState = {
        ...s,
        // The hub speaks now: what is on screen is live again.
        stale: false,
        savedAt: null,
        entities: [...base.entities, ...incoming],
        chips: [...base.chips, ...(m.chips ?? [])],
        rules: [...base.rules, ...(m.rules ?? [])],
        schedules: [...base.schedules, ...(m.schedules ?? [])],
        timers: [...base.timers, ...(m.timers ?? [])],
        scenes: [...base.scenes, ...(m.scenes ?? [])],
        groups: [...base.groups, ...(m.groups ?? [])],
        buttons: [...base.buttons, ...(m.buttons ?? []).map(withoutZeroBinding)],
        allowedDevices: [...base.allowedDevices, ...(m.devices ?? [])],
        pendingDevices: [...base.pendingDevices, ...(m.pending ?? [])],
      };
      return (m.last ?? true) ? { ...next, status: 'ready', error: null } : next;
    }
    case 'state': {
      let changed = false;
      const entities = s.entities.map((e) => {
        if (e.id !== m.entity) return e;
        const attrs = e.attrs.map((a) => {
          if (a.id !== m.attr || sameValue(a.value, m.value)) return a;
          changed = true;
          return { ...a, value: m.value };
        });
        return changed ? { ...e, attrs } : e;
      });
      return changed ? { ...s, entities } : s;
    }
    case 'entity':
      if (m.op === 'remove') {
        return s.entities.some((e) => e.id === m.id)
          ? { ...s, entities: s.entities.filter((e) => e.id !== m.id) }
          : s;
      } else {
        const i = s.entities.findIndex((e) => e.id === m.entity.id);
        const entities = s.entities.slice();
        if (i < 0) entities.push(m.entity);
        else entities[i] = mergePreviousReadings(m.entity, entities[i]);
        return { ...s, entities };
      }
    case 'chip': {
      const { type: _type, label, ...rest } = m;
      const i = s.chips.findIndex((c) => c.id === m.id);
      const chips = s.chips.slice();
      if (i < 0) chips.push({ ...rest, label: label ?? `chip${m.id}` });
      else chips[i] = { ...chips[i]!, ...rest, label: label ?? chips[i]!.label };
      return { ...s, chips };
    }
    case 'rules':
      return { ...s, rules: m.rules };
    case 'schedules':
      return { ...s, schedules: m.schedules };
    case 'timers':
      return { ...s, timers: m.timers };
    case 'device_ota': {
      const next: DeviceOtaSession = { phase: m.phase, status: m.status, percent: m.percent };
      const prev = s.deviceOta[m.entity];
      if (prev && prev.phase === next.phase && prev.status === next.status && prev.percent === next.percent) return s;
      return { ...s, deviceOta: { ...s.deviceOta, [m.entity]: next } };
    }
    case 'matter':
      return { ...s, matter: m };
    case 'hub':
      return { ...s, hub: m.hub };
    case 'time':
      return s.hub ? { ...s, hub: { ...s.hub, time: m.time, tz: m.tz, synced: m.synced } } : s;
    default:
      return s;
  }
}

function sameValue(a: unknown, b: unknown): boolean {
  if (Array.isArray(a) && Array.isArray(b)) return a.length === b.length && a.every((x, i) => x === b[i]);
  return a === b;
}

/** Convenience lookups for UI code. */
export function findEntity(s: HomeState, id: number): Entity | undefined {
  return s.entities.find((e) => e.id === id);
}
/** The hub writes `bound_to` as an entity id and 0 for "bound to nothing"
 *  (docs/app-protocol.md §5), while the app asks `bound_to !== null`. Translate at the
 *  boundary: left as 0 a free remote reads as bound to entity 0, which is no device, so its
 *  setup screen offers to disconnect it from nothing and never offers to bind it. */
function withoutZeroBinding(b: Button): Button {
  return b.bound_to === 0 ? { ...b, bound_to: null } : b;
}

export function attrValue(s: HomeState, entity: number, attr: number): Entity['attrs'][number]['value'] | undefined {
  return findEntity(s, entity)?.attrs.find((a) => a.id === attr)?.value;
}
/** The last firmware session the hub reported for a device, if any. */
export function deviceOtaState(s: HomeState, entity: number): DeviceOtaSession | undefined {
  return s.deviceOta[entity];
}
