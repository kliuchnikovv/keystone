import { describe, expect, it } from 'vitest';
import type { Button, ButtonFunction, GestureName } from '../src/model/buttons';
import {
  bindRequest, buttonRequest, buttonsFor, functionText, functionsFor,
  gestureOfEvent, gestureRows, gestureText, rowText, soleTarget,
} from '../src/model/buttons';
import { deviceShape, gridItems } from '../src/model/grid';
import type { Entity, Scene } from '../src/protocol/messages';

function remote(over: Partial<Button> = {}): Button {
  return { entity: 0x0102, seen: [], bound_to: null, bound_group: null, bind_pending: false, gestures: [], ...over };
}

const plug: Entity = {
  id: 0x0100, name: 'Table', room: 'Office', chip: 1, device: 'switch',
  attrs: [{ id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: true }],
};

const lamp: Entity = {
  id: 0x0101, name: 'Lamp', room: 'Office', chip: 1, device: 'light',
  attrs: [
    { id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: false },
    { id: 0x02, name: 'brightness', vt: 'u8', flags: ['r', 'w'], value: 100 },
  ],
};

const buttonEntity: Entity = {
  id: 0x0102, name: 'Remote', room: 'Office', chip: 1, device: 'button',
  attrs: [{ id: 0x60, name: 'event', vt: 'enum8', flags: ['r', 'rep'], value: 0 }],
};

describe('gestures', () => {
  it('reads On and Up as the top button, pressed and held', () => {
    expect(gestureText('on')).toBe('the top button');
    expect(gestureText('up')).toBe('the top button, held');
    expect(gestureText('off')).toBe('the bottom button');
    expect(gestureText('press')).toBe('the button');
    expect(gestureText('double')).toBe('the button, twice');
  });

  it('offers double and triple next to a press code the device has sent', () => {
    const rows = gestureRows(remote({ seen: ['press', 'hold'] }));
    expect(rows).toEqual(['press', 'hold', 'double', 'triple']);
  });

  it('offers no double while the remote is bound directly', () => {
    // The hub never sees the press, so it cannot count a second one.
    const rows = gestureRows(remote({ seen: ['on', 'off'], bound_to: 0x0100 }));
    expect(rows).toEqual(['on', 'off']);
  });
});

describe('the catalog of functions', () => {
  it('offers dim-while-held only on a dimmable target', () => {
    const onLamp = functionsFor(lamp, 'up', []).map((f) => f.op);
    expect(onLamp).toContain('dim_up');
    const onPlug = functionsFor(plug, 'up', []).map((f) => f.op);
    expect(onPlug).not.toContain('dim_up');
  });

  it('offers a scene only when the hub has one', () => {
    expect(functionsFor(null, 'press', []).map((f) => f.op)).not.toContain('scene');
    const scenes: Scene[] = [{ name: 'night', actions: [] }];
    expect(functionsFor(null, 'press', scenes).map((f) => f.op)).toContain('scene');
  });

  it('words a function with the device name', () => {
    const f: ButtonFunction = { op: 'toggle', target: 0x0100 };
    expect(functionText(f, [plug], [])).toBe('Switches Table');
    expect(functionText({ op: 'scene', scene: 'night' }, [plug], [])).toBe('Applies the scene night');
    expect(functionText({ op: 'none' }, [plug], [])).toBe('Does nothing');
  });

  it('drops a function whose device is gone', () => {
    // Entity ids are recycled, so a function pointing at a device that is no longer
    // on the hub must read as broken, not as a function on whatever took its id.
    const f: ButtonFunction = { op: 'toggle', target: 0x0999 };
    expect(functionText(f, [plug], [])).toBe('Switches a device that is gone');
  });
});

describe('requests', () => {
  it('builds button.set args in wire form', () => {
    const args = buttonRequest(remote(), 'double', { op: 'set', target: 0x0101, value: true });
    expect(args).toEqual({ entity: 0x0102, gesture: 'double', op: 'set', target: 0x0101, value: true });
  });

  it('builds bind args', () => {
    expect(bindRequest(0x0102, 0x0100)).toEqual({ entity: 0x0102, target: 0x0100 });
  });
});

describe('a remote and its device', () => {
  it('lists every remote that targets one device', () => {
    const a = remote({ entity: 0x0102, gestures: [{ gesture: 'on', op: 'toggle', target: 0x0100 }] });
    const b = remote({ entity: 0x0103, bound_to: 0x0100 });
    const c = remote({ entity: 0x0104, gestures: [{ gesture: 'on', op: 'toggle', target: 0x0101 }] });
    expect(buttonsFor(0x0100, [a, b, c]).map((x) => x.entity)).toEqual([0x0102, 0x0103]);
  });

  it('shows one remote in the menu of every device its keys drive', () => {
    // A remote whose keys are spread over several devices belongs to all of them: each one
    // has to be able to say what presses it, or the only way to find that key is to press it.
    const spread = remote({
      entity: 0x0104,
      gestures: [
        { gesture: 'on', op: 'toggle', target: 0x0100 },
        { gesture: 'off', op: 'set', target: 0x0101, value: false },
      ],
    });
    const other = remote({ entity: 0x0105, gestures: [{ gesture: 'on', op: 'toggle', target: 0x0102 }] });
    expect(buttonsFor(0x0100, [spread, other]).map((x) => x.entity)).toEqual([0x0104]);
    expect(buttonsFor(0x0101, [spread, other]).map((x) => x.entity)).toEqual([0x0104]);
    expect(buttonsFor(0x0102, [spread, other]).map((x) => x.entity)).toEqual([0x0105]);
  });

  it('reports the one device a remote drives, and nothing when it drives two', () => {
    expect(soleTarget(remote({ bound_to: 0x0100 }))).toBe(0x0100);
    expect(soleTarget(remote({
      gestures: [
        { gesture: 'on', op: 'toggle', target: 0x0100 },
        { gesture: 'off', op: 'toggle', target: 0x0101 },
      ],
    }))).toBeNull();
    expect(soleTarget(remote())).toBeNull();
  });
});

describe('the room grid', () => {
  it('keeps a button out of the room grid once it has a sole target', () => {
    const bound = remote({ bound_to: 0x0100 });
    const ids = gridItems([plug, buttonEntity], [bound]).map((i) => i.id);
    expect(ids).toEqual([0x0100]);
  });

  it('puts a button back in the grid when its target is gone', () => {
    const bound = remote({ bound_to: 0x0999 });
    const ids = gridItems([plug, buttonEntity], [bound]).map((i) => i.id);
    expect(ids).toContain(0x0102);
  });

  it('shows a remote nobody has set up as a tile', () => {
    const ids = gridItems([plug, buttonEntity], []).map((i) => i.id);
    expect(ids).toContain(0x0102);
    expect(deviceShape(buttonEntity)).toBe('square');
  });
});

describe('the event code', () => {
  it('reads a code as a gesture, and the pulse ends as none', () => {
    // hubproto::attr::ButtonEvent. Idle (0) and Release (4) end a pulse; they are not
    // gestures, and reading them as one would make every press look like two.
    expect(gestureOfEvent(1)).toBe('press');
    expect(gestureOfEvent(2)).toBe('double');
    expect(gestureOfEvent(5)).toBe('on');
    expect(gestureOfEvent(9)).toBe('triple');
    expect(gestureOfEvent(0)).toBeNull();
    expect(gestureOfEvent(4)).toBeNull();
    expect(gestureOfEvent(42)).toBeNull();
  });
});

// A remote handed straight to a device really does something when you press it — the
// device switches itself, with the hub out of the loop. Saying "does nothing yet" there
// is the app contradicting what the person is holding in their hand.
describe('what a key does, in the setup screen', () => {
  it('says a bound remote switches its device itself', () => {
    const b = remote({ seen: ['on', 'off'], bound_to: plug.id });
    expect(rowText(b, 'on', [plug], [])).toBe('Switches Table itself');
    expect(rowText(b, 'off', [plug], [])).toBe('Switches Table itself');
  });

  it('says a held key dims a device that dims, and nothing on one that does not', () => {
    const toLamp = remote({ seen: ['on', 'up', 'down'], bound_to: lamp.id });
    expect(rowText(toLamp, 'up', [lamp], [])).toBe('Brightens Lamp itself');
    expect(rowText(toLamp, 'down', [lamp], [])).toBe('Dims Lamp itself');
    // A plug has no brightness, so holding a key reaches nothing: only On/Off was bound.
    const toPlug = remote({ seen: ['on', 'up'], bound_to: plug.id });
    expect(rowText(toPlug, 'up', [plug], [])).toBe('Does nothing yet');
  });

  it('prefers a function the person set over the binding', () => {
    const b = remote({
      seen: ['on'], bound_to: plug.id,
      gestures: [{ gesture: 'on', op: 'toggle', target: lamp.id }],
    });
    expect(rowText(b, 'on', [plug, lamp], [])).toBe('Switches Lamp');
  });

  it('still says nothing yet when the remote is not bound and has no function', () => {
    expect(rowText(remote({ seen: ['on'] }), 'on', [plug], [])).toBe('Does nothing yet');
  });
});
