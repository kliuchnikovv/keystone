// Remotes: what a remote's keys are called, what a key can be made to do, and how a
// choice is sent to the hub.
//
// The wording lives here and not in the firmware on purpose. The hub reports the raw
// Zigbee code a remote sent — `on`, `off`, `up`, `down` — which is what the *device*
// means by its keys, not what the person sees. On an IKEA RODRET the On key is simply
// the top one, and holding it is the same key held. Naming that is a question about
// what people call things, so it belongs in the app, where it can change without a
// firmware flash.
import type {
  Button, ButtonFunction, ButtonGesture, ButtonOp, Entity, GestureName, Group, Scene,
} from '../protocol/messages';
import { deviceTitle } from './devices';

export type { Button, ButtonFunction, ButtonGesture, ButtonOp, GestureName };

/** The args object for a `req` — what `HubClient.req(op, args)` takes. */
export type ReqArgs = Record<string, unknown>;

/** Every gesture the hub understands, in the order a person would read them. */
export const ALL_GESTURES: GestureName[] = [
  'on', 'off', 'press', 'up', 'down', 'hold', 'double', 'triple',
];

const TEXT: Record<GestureName, string> = {
  on: 'the top button',
  off: 'the bottom button',
  press: 'the button',
  up: 'the top button, held',
  down: 'the bottom button, held',
  hold: 'the button, held',
  double: 'the button, twice',
  triple: 'the button, three times',
};

/** The hub reports the raw `event` enum; the app speaks in gestures. The order is
 *  hubproto::attr::ButtonEvent: 0 idle, 1 press, 2 double, 3 hold, 4 release, 5 on, 6 off,
 *  7 up, 8 down, 9 triple. Idle and release are the end of a pulse, not a gesture. */
const EVENT_GESTURES: (GestureName | null)[] = [
  null, 'press', 'double', 'hold', null, 'on', 'off', 'up', 'down', 'triple',
];

export function gestureOfEvent(code: number): GestureName | null {
  return EVENT_GESTURES[code] ?? null;
}

export function gestureText(g: GestureName): string {
  return TEXT[g];
}

/** Which rows the setup screen shows for this remote: the codes it has sent, plus the
 *  repeats the hub can count for it. A remote bound straight to a device sends its
 *  presses to that device, not to the hub, so the hub cannot count a second one —
 *  offering "twice" there would promise something that never fires. */
export function gestureRows(b: Button): GestureName[] {
  const seen = ALL_GESTURES.filter((g) => b.seen.includes(g) && g !== 'double' && g !== 'triple');
  const hasPress = seen.some((g) => g === 'on' || g === 'off' || g === 'press');
  if (!hasPress || isBound(b)) return seen;
  return [...seen, 'double', 'triple'];
}

function writable(e: Entity, name: string): boolean {
  return e.attrs.some((a) => a.name === name && a.flags.includes('w'));
}

/** What this key could be made to do, given the device it is pointed at and the scenes
 *  the hub has. `target` null = no device chosen yet, so only the device-free options. */
export function functionsFor(target: Entity | null, g: GestureName, scenes: Scene[]): ButtonFunction[] {
  const out: ButtonFunction[] = [{ op: 'none' }];
  if (target !== null) {
    const id = target.id;
    if (writable(target, 'on_off')) {
      out.push({ op: 'toggle', target: id });
      out.push({ op: 'set', target: id, value: true });
      out.push({ op: 'set', target: id, value: false });
    }
    // Dimming while a key is held only makes sense on a key that is held, and only on a
    // device that has a brightness to ramp.
    if ((g === 'up' || g === 'down' || g === 'hold') && writable(target, 'brightness')) {
      out.push({ op: g === 'down' ? 'dim_down' : 'dim_up', target: id });
    }
  }
  for (const s of scenes) out.push({ op: 'scene', scene: s.name });
  return out;
}

/** The function in words, for the row in the setup screen. */
export function functionText(f: ButtonFunction, entities: Entity[], scenes: Scene[],
                             groups: Group[] = []): string {
  if (f.op === 'none') return 'Does nothing';
  if (f.op === 'scene') {
    const known = scenes.length === 0 || scenes.some((s) => s.name === f.scene);
    return known ? `Applies the scene ${f.scene}` : `Applies a scene that is gone`;
  }
  if (f.group !== undefined) {
    // A group that belongs to this key has no name to show, so it is described by its size:
    // "2 devices" is what the person chose, and it is what they will recognise.
    const g = groups.find((x) => x.id === f.group);
    if (g === undefined) return 'Switches a group that is gone';
    return g.name !== '' ? `Switches ${g.name}` : `Switches ${g.members.length} devices`;
  }
  const e = entities.find((x) => x.id === f.target);
  // Entity ids are recycled, so a function whose device has left the hub must read as
  // broken rather than silently take the name of whatever holds that id now.
  const who = e ? deviceTitle(e) : 'a device that is gone';
  switch (f.op) {
    case 'toggle': return `Switches ${who}`;
    case 'dim_up': return `Brightens ${who} while held`;
    case 'dim_down': return `Dims ${who} while held`;
    case 'set': return `${f.value === false ? 'Turns off' : 'Turns on'} ${who}`;
  }
}

/** What a key does, as the setup screen says it.
 *
 *  A function the person set wins. Failing that, a remote handed straight to a device is
 *  not idle: pressing a key switches that device with the hub out of the loop, and the
 *  screen has to say so — "does nothing yet" next to a key that visibly works is the app
 *  contradicting the person's own hand. A held key reaches the device's brightness, and
 *  only when it has one: the bind covers Level only on a device that dims. */
export function rowText(b: Button, g: GestureName, entities: Entity[], scenes: Scene[],
                        groups: Group[] = []): string {
  const row = b.gestures.find((x) => x.gesture === g);
  if (row) return functionText(row, entities, scenes, groups);
  if (b.bound_group !== null) {
    const grp = groups.find((x) => x.id === b.bound_group);
    if (grp === undefined) return 'Switches a group that is gone';
    const who = grp.name !== '' ? grp.name : 'a group';
    // On and off only: the radio carries one binding per member, and a held key would walk
    // each lamp's brightness on its own, so the keys that dim are left saying nothing.
    if (g === 'on' || g === 'off' || g === 'press') return `Switches ${who} itself`;
    return 'Does nothing yet';
  }
  if (b.bound_to !== null) {
    const e = entities.find((x) => x.id === b.bound_to);
    const who = e ? deviceTitle(e) : 'a device that is gone';
    if (g === 'on' || g === 'off' || g === 'press') return `Switches ${who} itself`;
    if (e && writable(e, 'brightness')) {
      if (g === 'up') return `Brightens ${who} itself`;
      if (g === 'down') return `Dims ${who} itself`;
      if (g === 'hold') return `Changes the brightness of ${who} itself`;
    }
  }
  return 'Does nothing yet';
}

/** Is this remote handed straight to the radio — to one device, or to a whole group? Both
 *  mean the same thing for the screen: the hub does not act on this remote's presses. */
export function isBound(b: Pick<Button, 'bound_to' | 'bound_group'>): boolean {
  return b.bound_to !== null || b.bound_group !== null;
}

/** `button.set` args. `button.clear` is the same without `op`. */
export function buttonRequest(b: Button, g: GestureName, f: ButtonFunction): ReqArgs {
  const args: ReqArgs = { entity: b.entity, gesture: g, op: f.op };
  if (f.target !== undefined) args.target = f.target;
  if (f.value !== undefined) args.value = f.value;
  if (f.scene !== undefined) args.scene = f.scene;
  // A key that switches a group names the group instead of a device: one field or the
  // other, never both, because the hub stores one target per key.
  if (f.group !== undefined) args.group = f.group;
  return args;
}

export function bindRequest(button: number, target: number): ReqArgs {
  return { entity: button, target };
}

/** `button.bind` args for a whole group: the radio binds the remote to every member, so one
 *  key switches them all with no hub in the path. */
export function bindGroupRequest(button: number, group: number): ReqArgs {
  return { entity: button, group };
}

/** The group this remote is bound straight to, or null. */
export function boundGroup(b: Button, groups: Group[]): Group | null {
  if (b.bound_group === null) return null;
  return groups.find((g) => g.id === b.bound_group) ?? null;
}

/** Every remote that drives this device, bound or by a function. */
export function buttonsFor(entity: number, buttons: Button[]): Button[] {
  return buttons.filter(
    (b) => b.bound_to === entity || b.gestures.some((g) => g.target === entity),
  );
}

/** The one device this remote drives, or null when it drives none or several. A remote
 *  with a sole device belongs in that device's menu; one without belongs in the room. */
export function soleTarget(b: Button): number | null {
  if (b.bound_to !== null) return b.bound_to;
  const ids = new Set<number>();
  for (const g of b.gestures) {
    if (g.op === 'scene' || g.op === 'none' || g.target === undefined) return null;
    ids.add(g.target);
  }
  if (ids.size !== 1) return null;
  const [only] = ids;
  return only ?? null;
}
