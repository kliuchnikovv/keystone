// What a recipe offers is what this home can already run. A recipe that cannot be built
// here is not shown greyed out with "you need a motion sensor" — it is not shown.
import { describe, expect, it } from 'vitest';
import { recipesFor } from '../src/model/recipes';
import { nameProblem } from '../src/model/names';
import { initialState, type HomeState } from '../src/protocol/store';
import type { Entity } from '../src/protocol/messages';
import { defaultEntities } from '../tools/mock-hub/hub';

const attr = (id: number, name: string, vt: Entity['attrs'][number]['vt'], flags: string[], value: unknown) =>
  ({ id, name, vt, flags, value }) as Entity['attrs'][number];

const phone = (): Entity => ({
  id: 0xfe01, name: 'Anna', room: null, icon: null, chip: 0xfe, device: 'phone',
  attrs: [attr(0x52, 'home', 'bool', ['r'], true)],
});
const plug = (id: number, name: string): Entity => ({
  id, name, room: null, icon: null, chip: 1, device: 'switch',
  attrs: [attr(0x01, 'on_off', 'bool', ['r', 'w'], false)],
});
const light = (id: number, name: string, room: string | null = null): Entity => ({
  id, name, room, icon: null, chip: 1, device: 'light',
  attrs: [attr(0x01, 'on_off', 'bool', ['r', 'w'], false)],
});

const home = (entities: Entity[]): HomeState => ({ ...initialState, entities });
const ids = (h: HomeState) => recipesFor(h).map((r) => r.id);
const one = (h: HomeState, id: string) => recipesFor(h).find((r) => r.id === id)!;

describe('recipes', () => {
  it('offers nothing a home cannot run', () => {
    // No devices at all: nothing to offer, and no greyed-out rows either.
    expect(recipesFor(home([]))).toEqual([]);
    // A sensor that cannot be switched is not something to drive.
    const sensorOnly = defaultEntities().filter((e) => e.device === 'occupancy');
    expect(ids(home(sensorOnly))).toEqual([]);
    // Without a phone, the two arriving-and-leaving recipes are not offered.
    expect(ids(home([light(0x101, 'hall')]))).not.toContain('light-on-arrive');
    expect(ids(home([plug(0x100, 'plug1')]))).not.toContain('plugs-off-away');
  });

  it('"light on when I arrive" fills in the phone and the light, not an empty form', () => {
    const h = home([phone(), light(0x101, 'hall')]);
    const r = one(h, 'light-on-arrive');
    expect(r.detail).toContain('phone');
    const built = r.build(h)!;
    expect(built.draft.kind).toBe('device');
    expect(built.draft.trigger?.option?.entity).toBe(0xfe01);
    expect(built.draft.trigger?.value).toBe('on');
    expect(built.draft.actions).toHaveLength(1);
    expect(built.draft.actions[0]!.option?.entity).toBe(0x101);
    expect(built.draft.actions[0]!.value).toBe('on');
    expect(built.ask).toBeNull();
  });

  it('"plugs off when I leave" fills in every plug as separate actions', () => {
    const h = home([phone(), plug(0x100, 'plug1'), plug(0x102, 'plug2'), light(0x101, 'hall')]);
    const built = one(h, 'plugs-off-away').build(h)!;
    expect(built.draft.trigger?.value).toBe('off');          // away, not home
    expect(built.draft.actions.map((a) => a.option?.entity)).toEqual([0x100, 0x102]);
    expect(built.draft.actions.every((a) => a.value === 'off' && a.after === 0)).toBe(true);
    expect(built.ask).toBeNull();                            // every plug goes, nothing to choose
  });

  it('"the heater off after half an hour" fills in the device and a 30 minute delay', () => {
    const h = home([plug(0x100, 'heater')]);
    const built = one(h, 'off-after-a-while').build(h)!;
    expect(built.draft.kind).toBe('device');
    expect(built.draft.trigger?.option?.entity).toBe(0x100);
    expect(built.draft.trigger?.value).toBe('on');           // when it goes on
    expect(built.draft.actions).toHaveLength(1);
    expect(built.draft.actions[0]).toMatchObject({ value: 'off', after: 1800 });
  });

  it('asks which light when there are three, and recommends one first', () => {
    const h = home([phone(), light(0x101, 'hall'), light(0x103, 'bedroom'), light(0x104, 'kitchen')]);
    const built = one(h, 'light-on-arrive').build(h)!;
    expect(built.ask).not.toBeNull();
    expect(built.ask!.slot).toBe(0);
    expect(built.ask!.candidates).toHaveLength(3);
    // The hall light is what a person coming home means.
    expect(built.ask!.candidates[0]!.entity).toBe(0x101);
    // Everything else is already filled in, so only the choice is left.
    expect(built.draft.trigger?.option?.entity).toBe(0xfe01);
  });

  it('every recipe fills in a name the hub will take', () => {
    // A recipe writes the name for the person, so a name the hub refuses is a `bad_args`
    // about something they never typed — and the editor's maxLength does not catch a
    // value set in code. The rule here is the hub's own (core::app::valid_entity_name).
    const h = home([phone(), plug(0x100, 'heater'), plug(0x102, 'plug2'), light(0x101, 'hall')]);
    const bad: string[] = [];
    for (const r of recipesFor(h)) {
      const built = r.build(h);
      if (!built) continue;
      const why = nameProblem(built.draft.name);
      if (why) bad.push(`${r.id}: "${built.draft.name}" — ${why}`);
    }
    expect(bad).toEqual([]);
  });

  it('asks nothing when there is only one candidate', () => {
    const h = home([phone(), light(0x101, 'hall')]);
    expect(one(h, 'light-on-arrive').build(h)!.ask).toBeNull();
  });
});
