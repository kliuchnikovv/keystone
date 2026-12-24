import { describe, expect, it } from 'vitest';
import type { Entity, ServerMessage } from '../src/protocol/messages';
import { attrValue, findEntity, initialState, markedStale, reduce, withStatus } from '../src/protocol/store';
import { defaultChips, defaultEntities } from '../tools/mock-hub/hub';

const snapshot = (): ServerMessage => ({
  type: 'snapshot',
  entities: defaultEntities(),
  chips: defaultChips(),
  rules: [],
  schedules: [],
  timers: [],
});

describe('reduce', () => {
  it('a snapshot fills the state and marks it ready', () => {
    const s = reduce(withStatus(initialState, 'authenticating', 'busy'), snapshot());
    expect(s.status).toBe('ready');
    expect(s.error).toBeNull();
    expect(s.entities).toHaveLength(defaultEntities().length);
    expect(s.chips.map((c) => c.label)).toEqual(['zigbee', 'thread']);
  });

  it('a split snapshot is only ready after the last part, and part 0 starts over', () => {
    const ents = defaultEntities();
    let s = withStatus(initialState, 'authenticating');
    s = reduce(s, { type: 'snapshot', part: 0, last: false, entities: ents.slice(0, 2) });
    expect(s.status).toBe('authenticating');
    expect(s.entities).toHaveLength(2);
    s = reduce(s, { type: 'snapshot', part: 1, last: true, entities: ents.slice(2), chips: defaultChips() });
    expect(s.status).toBe('ready');
    expect(s.entities.map((e) => e.id)).toEqual(ents.map((e) => e.id));
    expect(s.chips).toHaveLength(2);
    // A resync (part 0 again) replaces, it does not duplicate.
    s = reduce(s, { type: 'snapshot', part: 0, last: true, entities: ents.slice(0, 1), chips: [] });
    expect(s.entities).toHaveLength(1);
    expect(s.chips).toEqual([]);
    expect(s.status).toBe('ready');
  });

  it('a state event changes one attribute and keeps untouched objects identical', () => {
    const a = reduce(initialState, snapshot());
    const b = reduce(a, { type: 'state', entity: 0x0100, attr: 0x13, value: 42 });
    expect(attrValue(b, 0x0100, 0x13)).toBe(42);
    expect(findEntity(b, 0x0101)).toBe(findEntity(a, 0x0101)); // other entity: same object
    expect(b).not.toBe(a);
  });

  it('a state event with the same value, or for an unknown target, returns the same state', () => {
    const a = reduce(initialState, snapshot());
    expect(reduce(a, { type: 'state', entity: 0x0100, attr: 0x01, value: true })).toBe(a);
    expect(reduce(a, { type: 'state', entity: 0x9999, attr: 0x01, value: true })).toBe(a);
    expect(reduce(a, { type: 'state', entity: 0x0100, attr: 0x77, value: 1 })).toBe(a);
  });

  it('compares xy values by content', () => {
    const xy: Entity = {
      id: 7, name: null, room: null, chip: 1, device: 'light',
      attrs: [{ id: 3, name: 'color_xy', vt: 'xy', flags: ['r', 'w'], value: [100, 200] }],
    };
    const a = reduce(initialState, { type: 'entity', op: 'add', entity: xy });
    expect(reduce(a, { type: 'state', entity: 7, attr: 3, value: [100, 200] })).toBe(a);
    expect(attrValue(reduce(a, { type: 'state', entity: 7, attr: 3, value: [1, 2] }), 7, 3)).toEqual([1, 2]);
  });

  it('entity add is an upsert, remove deletes', () => {
    const a = reduce(initialState, snapshot());
    const renamed = { ...findEntity(a, 0x0100)!, name: 'kitchen' };
    const b = reduce(a, { type: 'entity', op: 'add', entity: renamed });
    expect(b.entities).toHaveLength(defaultEntities().length);
    expect(findEntity(b, 0x0100)!.name).toBe('kitchen');
    const fresh: Entity = { id: 0x0200, name: null, room: null, chip: 2, device: 'switch', attrs: [] };
    expect(reduce(b, { type: 'entity', op: 'add', entity: fresh }).entities).toHaveLength(defaultEntities().length + 1);
    const c = reduce(b, { type: 'entity', op: 'remove', id: 0x0100 });
    expect(c.entities.map((e) => e.id)).toEqual([0x0101, 0x0102, 0x0103]);
    expect(reduce(c, { type: 'entity', op: 'remove', id: 0x0100 })).toBe(c); // already gone
  });

  it('a chip event merges into the known chip and can introduce a new one', () => {
    const a = reduce(initialState, snapshot());
    const b = reduce(a, { type: 'chip', id: 1, status: 'silent', boot_id: 129, reboots: 0, telemetry: {} });
    expect(b.chips.find((c) => c.id === 1)).toMatchObject({ status: 'silent', label: 'zigbee' });
    const c = reduce(b, { type: 'chip', id: 3, status: 'seen', boot_id: 1, reboots: 0, telemetry: {} });
    expect(c.chips.find((x) => x.id === 3)!.label).toBe('chip3');
  });

  it('list events replace the lists; time updates the hub info', () => {
    let s = reduce(initialState, { type: 'welcome', v: 1, hub: { name: 'h', fw: 'x', time: 1, tz: 'UTC', synced: false } });
    s = reduce(s, { type: 'time', time: 99, tz: 'Europe/Prague', synced: true });
    expect(s.hub).toMatchObject({ time: 99, tz: 'Europe/Prague', synced: true, name: 'h' });
    s = reduce(s, { type: 'timers', timers: [{ index: 0, entity: 1, attr: 1, action: 'on', left_s: 5 }] });
    s = reduce(s, { type: 'schedules', schedules: [{ index: 0, time: '22:00', days: 'daily', entity: 1, attr: 1, action: 'off' }] });
    s = reduce(s, { type: 'rules', rules: [{ index: 0, when: { entity: 1, attr: 1, op: 'any' }, then: { entity: 2, attr: 1, value: true } }] });
    expect([s.timers.length, s.schedules.length, s.rules.length]).toEqual([1, 1, 1]);
  });

  it('messages without state (ack, error) leave the state untouched', () => {
    const a = reduce(initialState, snapshot());
    expect(reduce(a, { type: 'ack', id: 1, status: 'ok' })).toBe(a);
    expect(reduce(a, { type: 'error', code: 'busy' })).toBe(a);
  });

  it('the state kept when the link drops is marked as not live', () => {
    const a = withStatus(reduce(initialState, snapshot()), 'reconnecting', 'busy');
    const c = markedStale(a, 1000);
    expect(c.entities).toHaveLength(defaultEntities().length); // the devices stay on screen
    expect(c.stale).toBe(true);
    expect(c.savedAt).toBe(1000);
    expect(c).toMatchObject({ status: 'reconnecting', error: 'busy' });
    // An already stale state keeps the moment it was stale at.
    expect(markedStale(c, 2000).savedAt).toBe(1000);
  });

  it('a snapshot makes the state live again', () => {
    const a = markedStale(reduce(initialState, snapshot()), 1000);
    expect(reduce(a, snapshot()).stale).toBe(false);
    expect(reduce(a, snapshot()).savedAt).toBeNull();
  });

  it('keeps last known read-only sensor values when a resync snapshot reports null', () => {
    const sensor = {
      id: 0x0300,
      chip: 3,
      device: 'sensor',
      name: 'Climate',
      room: 'Bedroom',
      attrs: [
        { id: 0x10, name: 'temperature', vt: 'i16' as const, value: 224, flags: ['r', 'rep'] as ('r' | 'w' | 'rep')[] },
        { id: 0x11, name: 'humidity', vt: 'u16' as const, value: 540, flags: ['r', 'rep'] as ('r' | 'w' | 'rep')[] },
        { id: 0x01, name: 'on_off', vt: 'bool' as const, value: true, flags: ['r', 'w', 'rep'] as ('r' | 'w' | 'rep')[] },
      ],
    };
    const withReadings = reduce(initialState, { type: 'snapshot', entities: [sensor], chips: [], rules: [], schedules: [], timers: [], scenes: [] });
    const nulled = {
      ...sensor,
      attrs: sensor.attrs.map((a) => ({ ...a, value: null })),
    };
    const afterResync = reduce(withReadings, { type: 'snapshot', entities: [nulled], chips: [], rules: [], schedules: [], timers: [], scenes: [] });
    const e = afterResync.entities[0]!;
    expect(e.attrs.find((a) => a.id === 0x10)?.value).toBe(224);
    expect(e.attrs.find((a) => a.id === 0x11)?.value).toBe(540);
    // Writable actuator values are not carried over.
    expect(e.attrs.find((a) => a.id === 0x01)?.value).toBeNull();
  });
});

describe('a remote that is bound to nothing', () => {
  it('reads the wire 0 as no binding at all', () => {
    // The hub writes bound_to as an entity id and 0 for "none" (docs/app-protocol.md §5),
    // but the app asks `bound_to !== null` everywhere. Left as 0 the remote reads as bound
    // to entity 0: its setup screen offers to disconnect it from a device that does not
    // exist, and never offers to bind it to one.
    const s = reduce(initialState, {
      ...snapshot(),
      buttons: [{ entity: 0x0104, seen: ['on'], bound_to: 0, bound_group: null, bind_pending: false, gestures: [] }],
    } as ServerMessage);
    expect(s.buttons[0]?.bound_to).toBeNull();
  });

  it('keeps a real binding as it is', () => {
    const s = reduce(initialState, {
      ...snapshot(),
      buttons: [{ entity: 0x0104, seen: ['on'], bound_to: 0x0103, bound_group: null, bind_pending: false, gestures: [] }],
    } as ServerMessage);
    expect(s.buttons[0]?.bound_to).toBe(0x0103);
  });
});
