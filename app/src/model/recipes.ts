// The automations this home can already run.
//
// A recipe is not a form with the fields left empty, and not a wish ("you could do this
// if you bought a motion sensor"). It is a scenario the devices in THIS house can carry
// out: a phone and a light, a phone and some plugs, a device that says when it goes on.
// A recipe that cannot be built here is not shown at all — a greyed-out row is a shop,
// not a home.
//
// Tapping one fills in everything that does not depend on a choice, and asks only where
// the choice is real: with one candidate it is picked silently, with three the editor
// opens filled in and the choice is put in front of the person, the likeliest first.
// "One tap and done" was refused on purpose: a wrong guess here is quiet — the light
// comes on in the wrong room and nobody knows why.

import { attrOf, deviceTitle, primarySwitch } from './devices';
import { roomOf } from './rooms';
import {
  attrOptions,
  emptyAutomationDraft,
  type ActionDraft,
  type AttrOption,
  type AutomationDraft,
  type ConditionDraft,
} from './automation';
import type { Attr, Entity } from '../protocol/messages';
import type { HomeState } from '../protocol/store';
import type { GlyphName } from '../ui/Glyph';

/** What a recipe built, and the one choice it could not make alone. */
export interface Built {
  draft: AutomationDraft;
  /** Which step is in question, and what it could be. The first candidate is the pick. */
  ask: { slot: number; candidates: AttrOption[] } | null;
}

export interface Recipe {
  id: string;
  icon: GlyphName;
  title: string;
  /** What it is built from in this home: "You have a phone and 3 lights." */
  detail: string;
  build(home: HomeState): Built | null;
}

/** The option that stands for one attribute of one device. */
function optionFor(e: Entity, a: Attr): AttrOption {
  return attrOptions([e]).find((o) => o.attr === a.id) ?? {
    entity: e.id,
    attr: a.id,
    label: `${deviceTitle(e)} · ${a.name}`,
    name: a.name,
    vt: a.vt,
    writable: a.flags.includes('w'),
  };
}

function condition(e: Entity, a: Attr, value: string): ConditionDraft {
  return { option: optionFor(e, a), op: '==', value };
}

function step(e: Entity, a: Attr, value: string, after = 0): ActionDraft {
  return { option: optionFor(e, a), value, scene: null, after };
}

/** The phone that says whether somebody is home, if this home has one. */
function phoneOf(entities: Entity[]): { phone: Entity; home: Attr } | null {
  for (const e of entities) {
    if (e.device !== 'phone') continue;
    const at = attrOf(e, 'home');
    if (at) return { phone: e, home: at };
  }
  return null;
}

/** Everything of one kind that can be switched. */
function switchablesOf(entities: Entity[], kind: string): { entity: Entity; sw: Attr }[] {
  const out: { entity: Entity; sw: Attr }[] = [];
  for (const e of entities) {
    if (e.device !== kind) continue;
    const sw = primarySwitch(e);
    if (sw) out.push({ entity: e, sw });
  }
  return out;
}

/** Which light a person coming home means: the one by the door, else the first. */
function byTheDoor(lights: { entity: Entity; sw: Attr }[]): { entity: Entity; sw: Attr }[] {
  const near = /hall|entry|entrance|corridor|door|porch/i;
  const score = (x: { entity: Entity }) =>
    near.test(deviceTitle(x.entity)) || near.test(roomOf(x.entity) ?? '') ? 0 : 1;
  return [...lights].sort((a, b) => score(a) - score(b));
}

function count(n: number, one: string, many = `${one}s`): string {
  return `${n} ${n === 1 ? one : many}`;
}

/** Everything this home can switch, whatever kind it is. */
function anySwitchable(entities: Entity[]): { entity: Entity; sw: Attr }[] {
  const out: { entity: Entity; sw: Attr }[] = [];
  for (const e of entities) {
    if (e.device === 'phone' || e.device === 'chip') continue;
    const sw = primarySwitch(e);
    if (sw) out.push({ entity: e, sw });
  }
  return out;
}

// A recipe writes the name, so it has to be a name the hub takes: at most 15 characters
// (core::app::valid_entity_name). The guard test in test/recipes.test.ts holds every
// recipe to that, because the editor's maxLength does not catch a name set in code.
/** Every recipe this home can run, best first. */
export function recipesFor(home: HomeState): Recipe[] {
  const entities = home.entities;
  const out: Recipe[] = [];
  const who = phoneOf(entities);
  const lights = switchablesOf(entities, 'light');
  const plugs = switchablesOf(entities, 'switch');
  const switchable = anySwitchable(entities);

  if (who && lights.length > 0) {
    out.push({
      id: 'light-on-arrive',
      icon: 'light',
      title: 'Turn the light on when I get home',
      detail: `You have a phone and ${count(lights.length, 'light')}.`,
      build: (h) => {
        const ls = byTheDoor(switchablesOf(h.entities, 'light'));
        const p = phoneOf(h.entities);
        if (!p || ls.length === 0) return null;
        const draft = emptyAutomationDraft('device');
        draft.trigger = condition(p.phone, p.home, 'on');
        draft.actions = [step(ls[0]!.entity, ls[0]!.sw, 'on')];
        draft.name = 'Light when home';
        return {
          draft,
          ask: ls.length > 1 ? { slot: 0, candidates: ls.map((x) => optionFor(x.entity, x.sw)) } : null,
        };
      },
    });
  }

  if (who && plugs.length > 0) {
    out.push({
      id: 'plugs-off-away',
      icon: 'plug',
      title: 'Turn the plugs off when I leave',
      detail: `You have a phone and ${count(plugs.length, 'plug')}.`,
      build: (h) => {
        const p = phoneOf(h.entities);
        const ps = switchablesOf(h.entities, 'switch');
        if (!p || ps.length === 0) return null;
        const draft = emptyAutomationDraft('device');
        // "Away" is the phone's `home` being false — not a value the person types.
        draft.trigger = condition(p.phone, p.home, 'off');
        // Every plug goes: that is what "the plugs" means, so there is nothing to choose.
        draft.actions = ps.map((x) => step(x.entity, x.sw, 'off'));
        draft.name = 'Plugs off away';
        return { draft, ask: null };
      },
    });
  }

  if (switchable.length > 0) {
    out.push({
      id: 'off-after-a-while',
      icon: 'timer',
      title: 'Turn something off a while after it goes on',
      detail: `${count(switchable.length, 'device')} that say when they are switched on.`,
      build: (h) => {
        const all = anySwitchable(h.entities);
        if (all.length === 0) return null;
        const first = all[0]!;
        const draft = emptyAutomationDraft('device');
        // The automation watches the device itself: when it goes on, half an hour later
        // it goes off. This is the heater, and it is why a step carries its own wait.
        draft.trigger = condition(first.entity, first.sw, 'on');
        draft.actions = [step(first.entity, first.sw, 'off', 1800)];
        draft.name = 'Off after 30m';
        return {
          draft,
          ask: all.length > 1 ? { slot: 0, candidates: all.map((x) => optionFor(x.entity, x.sw)) } : null,
        };
      },
    });

    out.push({
      id: 'all-off-at-night',
      icon: 'schedule',
      title: 'Switch everything off at night',
      detail: `${count(switchable.length, 'device')} you could switch off.`,
      build: (h) => {
        const all = anySwitchable(h.entities);
        if (all.length === 0) return null;
        const draft = emptyAutomationDraft('timeOfDay');
        draft.time = '23:00';
        draft.days = 'daily';
        draft.actions = all.slice(0, 8).map((x) => step(x.entity, x.sw, 'off'));
        draft.name = 'All off tonight';
        return { draft, ask: null };
      },
    });
  }

  // A motion sensor and a light in the same room.
  for (const motion of entities) {
    if (motion.device !== 'occupancy') continue;
    const occupied = attrOf(motion, 'occupied');
    if (!occupied) continue;
    const room = roomOf(motion);
    const here = lights.filter((x) => room === null || roomOf(x.entity) === room);
    if (here.length === 0) continue;
    out.push({
      id: 'light-on-motion',
      icon: 'occupancy',
      title: 'Turn the light on when there is motion',
      detail: `You have a motion sensor and ${count(here.length, 'light')}${room ? ` in the ${room}` : ''}.`,
      build: (h) => {
        const m = h.entities.find((e) => e.id === motion.id);
        const at = m ? attrOf(m, 'occupied') : undefined;
        const ls = switchablesOf(h.entities, 'light').filter((x) => room === null || roomOf(x.entity) === room);
        if (!m || !at || ls.length === 0) return null;
        const draft = emptyAutomationDraft('device');
        draft.trigger = condition(m, at, 'on');
        draft.actions = [step(ls[0]!.entity, ls[0]!.sw, 'on')];
        draft.name = 'Light on motion';
        return {
          draft,
          ask: ls.length > 1 ? { slot: 0, candidates: ls.map((x) => optionFor(x.entity, x.sw)) } : null,
        };
      },
    });
    break;
  }

  return out;
}
