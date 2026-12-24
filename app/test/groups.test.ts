import { describe, expect, it } from 'vitest';
import type { Group } from '../src/protocol/messages';
import type { Entity } from '../src/protocol/messages';
import {
  groupPutRequest, groupState, groupSummary, groupsIn, hiddenByGroups, visibleGroups,
} from '../src/model/groups';
import { gridItems } from '../src/model/grid';
import type { Button } from '../src/model/buttons';
import { functionText, soleTarget } from '../src/model/buttons';

function sw(id: number, on: boolean | null, room = 'Office'): Entity {
  return {
    id, name: `Lamp ${id}`, room, chip: 1, device: 'switch',
    attrs: [{ id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: on }],
  };
}

function group(over: Partial<Group> = {}): Group {
  return { id: 3, name: 'Lamps', room: 'Office', icon: null, visible: true, members: [0x0100, 0x0101], ...over };
}

describe('what a group is doing', () => {
  it('says how many of a group are on', () => {
    const entities = [sw(0x0100, true), sw(0x0101, false)];
    expect(groupState(group(), entities)).toEqual({ on: 1, total: 2, unknown: 0 });
    expect(groupSummary(group(), entities)).toBe('1 of 2 on');
  });

  it('counts a device whose value is unknown as on, like the hub does', () => {
    // The hub turns the group off when any member might be lit (docs/app-protocol.md 5,
    // group.apply). The app must say the same, or the tile and the tap disagree.
    const entities = [sw(0x0100, null), sw(0x0101, false)];
    expect(groupState(group(), entities)).toEqual({ on: 1, total: 2, unknown: 1 });
  });

  it('ignores a member the hub no longer has', () => {
    expect(groupState(group(), [sw(0x0100, true)])).toEqual({ on: 1, total: 1, unknown: 0 });
  });

  it('reads an empty group as nothing on', () => {
    expect(groupSummary(group({ members: [] }), [])).toBe('nothing in it');
  });
});

describe('which groups a room shows', () => {
  it('leaves out the groups that belong to a remote', () => {
    const all = [group(), group({ id: 4, name: '', visible: false, members: [0x0102] })];
    expect(visibleGroups(all).map((g) => g.id)).toEqual([3]);
  });

  it('puts a group in its own room', () => {
    const all = [group(), group({ id: 5, name: 'Hall', room: 'Hall', members: [0x0102] })];
    expect(groupsIn('Office', all).map((g) => g.id)).toEqual([3]);
    expect(groupsIn(null, all).map((g) => g.id)).toEqual([]);
  });

  it('treats a group with no room as unassigned, not as a room called nothing', () => {
    // A hub that writes an unset room as "" (and a cache written by an older build) must not
    // make the group vanish: no room bucket is called "", so it would be drawn nowhere while
    // its members are already gone from the grid.
    const g: Group = { id: 3, name: 'Lamps', room: '' as unknown as null, visible: true, members: [1] };
    expect(groupsIn(null, [g]).map((x) => x.id)).toEqual([3]);
  });
});

describe('a device that is inside a group', () => {
  it('is hidden from the grid, so the same thing is not on screen twice', () => {
    const hidden = hiddenByGroups([group()]);
    expect(hidden.has(0x0100)).toBe(true);
    expect(hidden.has(0x0101)).toBe(true);
    expect(hidden.has(0x0999)).toBe(false);
  });

  it('keeps a device visible when its only group belongs to a remote', () => {
    const hidden = hiddenByGroups([group({ visible: false, name: '' })]);
    expect(hidden.size).toBe(0);
  });

  it('is left out of the room grid', () => {
    const entities = [sw(0x0100, true), sw(0x0101, false), sw(0x0102, false)];
    const ids = gridItems(entities, [], hiddenByGroups([group()])).map((i) => i.id);
    expect(ids).toEqual([0x0102]);
  });
});

describe('a key that switches a group', () => {
  const remote: Button = {
    entity: 0x0104, seen: ['on'], bound_to: null, bound_group: null, bind_pending: false,
    gestures: [{ gesture: 'on', op: 'toggle', group: 3 }],
  };

  it('reads as words', () => {
    expect(functionText(remote.gestures[0]!, [], [], [group()])).toBe('Switches Lamps');
  });

  it('says so even when the group has no name of its own', () => {
    const hidden = group({ id: 3, name: '', visible: false, members: [0x0100, 0x0101] });
    expect(functionText(remote.gestures[0]!, [], [], [hidden])).toBe('Switches 2 devices');
  });

  it('leaves the remote a tile of its own', () => {
    // A remote that drives one device moves into that device's menu. A group is not one
    // device, so the remote stays where it is.
    expect(soleTarget(remote)).toBe(null);
  });
});

describe('the request that saves a group', () => {
  it('names the members and whether a person can see it', () => {
    expect(groupPutRequest({ name: 'Lamps', room: 'Office', members: [0x0100, 0x0101] }))
      .toEqual({ name: 'Lamps', room: 'Office', visible: true, members: [0x0100, 0x0101] });
  });

  it('keeps the id when a group is being changed', () => {
    expect(groupPutRequest({ id: 3, name: 'Lamps', members: [0x0100] }).id).toBe(3);
  });

  it('sends no name for a group that belongs to a key', () => {
    const args = groupPutRequest({ visible: false, members: [0x0100, 0x0101] });
    expect(args.visible).toBe(false);
    expect(args.name).toBeUndefined();
  });
});

describe('what a group is', () => {
  it('draws the purpose the person chose, and the group mark when there is none', async () => {
    const { groupIcon } = await import('../src/model/groups');
    expect(groupIcon(group({ icon: 'lamp' }))).toBe('lamp');
    expect(groupIcon(group())).toBe('group');
    // A slug this build has no picture for must not reach Glyph as a name it cannot draw.
    expect(groupIcon(group({ icon: 'teleporter' }))).toBe('group');
  });

  it('only sends the icon when the draft says something about it', async () => {
    const { groupPutRequest } = await import('../src/model/groups');
    const base = { id: 3, name: 'Lamps', members: [0x0100] };
    // Silence keeps what the hub has: renaming a group must not take its picture away.
    expect('icon' in groupPutRequest(base)).toBe(false);
    expect(groupPutRequest({ ...base, icon: 'lamp' }).icon).toBe('lamp');
    expect(groupPutRequest({ ...base, icon: null }).icon).toBeNull();
  });
});

describe('the cache', () => {
  it('keeps the groups, so a room still reads right before the hub answers', async () => {
    const { decodeCache, encodeCache } = await import('../src/protocol/cache');
    const { initialState } = await import('../src/protocol/store');
    const raw = encodeCache({ ...initialState, groups: [group()] }, 'wss://hub/ws', 1000);
    const back = decodeCache(raw);
    expect(back?.groups).toEqual([group()]);
  });

  it('keeps what the group is', async () => {
    const { decodeCache, encodeCache } = await import('../src/protocol/cache');
    const { initialState } = await import('../src/protocol/store');
    const raw = encodeCache({ ...initialState, groups: [group({ icon: 'lamp' })] }, 'wss://hub/ws', 1000);
    expect(decodeCache(raw)?.groups[0]?.icon).toBe('lamp');
  });

  it('drops a group that makes no sense instead of losing the rest', async () => {
    const { decodeCache } = await import('../src/protocol/cache');
    const raw = JSON.stringify({
      v: 1, savedAt: 1000, url: 'wss://hub/ws',
      groups: [{ id: 'three' }, { id: 3, name: 'Lamps', room: null, visible: true, members: [1] }],
    });
    const back = decodeCache(raw);
    expect(back?.groups.map((g) => g.id)).toEqual([3]);
  });
});
