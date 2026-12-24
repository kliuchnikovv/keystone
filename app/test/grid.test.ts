// The device grid: a shape per device and a layout that gives every button its place.
import { describe, expect, it } from 'vitest';
import { GRID_COLUMNS, GRID_GAP, GRID_ROW_HEIGHT, deviceShape, gridColumn, gridItems, gridLayout } from '../src/model/grid';
import type { Button, Entity, GestureName } from '../src/protocol/messages';

function device(id: number, kind: 'switch' | 'sensor' | 'climate', name: string | null = null): Entity {
  if (kind === 'switch') {
    return { id, chip: 1, device: 'switch', name, room: null, attrs: [{ id: 0x01, name: 'on_off', vt: 'bool', flags: ['r', 'w'], value: true }] };
  }
  if (kind === 'sensor') {
    return { id, chip: 1, device: 'sensor', name, room: null, attrs: [{ id: 0x50, name: 'temperature', vt: 'i16', flags: ['r'], value: 21 }] };
  }
  return {
    id,
    chip: 1,
    device: 'climate',
    name,
    room: null,
    attrs: [
      { id: 0x20, name: 'temperature', vt: 'i16', flags: ['r'], value: 21 },
      { id: 0x21, name: 'humidity', vt: 'u8', flags: ['r'], value: 48 },
    ],
  };
}

describe('the shape of a device button', () => {
  it('a switchable device is a compact tile like a sensor', () => {
    expect(deviceShape(device(1, 'switch'))).toBe('square');
  });

  it('a sensor with one reading is a square', () => {
    expect(deviceShape(device(2, 'sensor'))).toBe('square');
  });

  it('a device with more to say is tall', () => {
    expect(deviceShape(device(3, 'climate'))).toBe('tall');
  });
});

describe('the grid', () => {
  const width = 358;  // a phone without the screen's margins
  const column = gridColumn(width);

  it('a cell is a third of the width — the button is compact', () => {
    expect(GRID_COLUMNS).toBe(3);
    expect(column).toBeCloseTo((width - GRID_GAP * 2) / 3);
    expect(column).toBeLessThan(width / 2);
  });

  it('a wide button takes the whole row', () => {
    const { boxes, height } = gridLayout([{ id: 1, shape: 'wide' }], width);
    expect(boxes).toHaveLength(1);
    expect(boxes[0]).toMatchObject({ id: 1, x: 0, y: 0, width, height: GRID_ROW_HEIGHT });
    expect(height).toBe(GRID_ROW_HEIGHT);
  });

  it('three squares share a row', () => {
    const { boxes, height } = gridLayout(
      [{ id: 1, shape: 'square' }, { id: 2, shape: 'square' }, { id: 3, shape: 'square' }],
      width,
    );
    expect(boxes[0]).toMatchObject({ x: 0, y: 0, width: column, height: GRID_ROW_HEIGHT });
    expect(boxes[1]).toMatchObject({ x: column + GRID_GAP, y: 0 });
    expect(boxes[2]).toMatchObject({ x: (column + GRID_GAP) * 2, y: 0 });
    expect(height).toBe(GRID_ROW_HEIGHT);
  });

  it('a fourth square starts the next row', () => {
    const { boxes } = gridLayout(
      [{ id: 1, shape: 'square' }, { id: 2, shape: 'square' }, { id: 3, shape: 'square' }, { id: 4, shape: 'square' }],
      width,
    );
    expect(boxes[3]).toMatchObject({ x: 0, y: GRID_ROW_HEIGHT + GRID_GAP });
  });

  it('a wide button starts its own row', () => {
    const { boxes } = gridLayout(
      [{ id: 1, shape: 'square' }, { id: 2, shape: 'wide' }, { id: 3, shape: 'square' }],
      width,
    );
    expect(boxes[0]).toMatchObject({ id: 1, y: 0 });
    expect(boxes[1]).toMatchObject({ id: 2, y: GRID_ROW_HEIGHT + GRID_GAP, width });
    // The third one waits for the wide button's row.
    expect(boxes[2]).toMatchObject({ id: 3, y: GRID_ROW_HEIGHT + GRID_GAP + GRID_ROW_HEIGHT + GRID_GAP });
  });

  it('a tall button makes its row taller', () => {
    const { boxes, height } = gridLayout(
      [{ id: 1, shape: 'tall' }, { id: 2, shape: 'square' }],
      width,
    );
    const tall = Math.round(column * 1.35);
    expect(boxes[0]).toMatchObject({ id: 1, height: tall, y: 0 });
    expect(boxes[1]).toMatchObject({ id: 2, height: GRID_ROW_HEIGHT, y: 0 });
    expect(height).toBe(tall);
  });

  it('an empty grid is empty', () => {
    expect(gridLayout([], width)).toEqual({ boxes: [], height: 0 });
  });
});

describe('a remote in the grid', () => {
  const remote = (over: Partial<Button> = {}): Button => ({
    entity: 0x0102, seen: ['on'], bound_to: null, bound_group: null, bind_pending: false, gestures: [], ...over,
  });
  const remoteEntity: Entity = {
    id: 0x0102, chip: 1, device: 'button', name: 'Remote', room: null,
    attrs: [{ id: 0x60, name: 'event', vt: 'u8', flags: ['r'], value: 0 }],
  };

  it('is not a device of its own once it is bound to one', () => {
    // A bound remote switches that device by itself; it belongs in that device's
    // sheet under "Controlled by", not as a second tile beside it.
    const items = gridItems([device(0x0100, 'switch'), remoteEntity],
                            [remote({ bound_to: 0x0100 })]);
    expect(items.map((i) => i.id)).toEqual([0x0100]);
  });

  it('is not a device of its own while the bind is still on its way', () => {
    // The coordinator confirms a bind only when the remote next wakes up. Until then
    // the hub says bind_pending, and a tile that appears and vanishes again reads as
    // a device coming and going.
    const items = gridItems([device(0x0100, 'switch'), remoteEntity],
                            [remote({ bound_to: 0x0100, bind_pending: true })]);
    expect(items.map((i) => i.id)).toEqual([0x0100]);
  });

  it('keeps its own tile when it drives nothing yet', () => {
    const items = gridItems([device(0x0100, 'switch'), remoteEntity], [remote()]);
    expect(items.map((i) => i.id)).toEqual([0x0100, 0x0102]);
  });

  it('keeps its own tile when the device it is bound to is gone', () => {
    // Hiding it would leave no way to reach its setup at all.
    const items = gridItems([remoteEntity], [remote({ bound_to: 0x0100 })]);
    expect(items.map((i) => i.id)).toEqual([0x0102]);
  });
});

describe('a remote whose keys are only partly in use', () => {
  const remoteEntity: Entity = {
    id: 0x0102, chip: 1, device: 'button', name: 'Remote', room: null,
    attrs: [{ id: 0x60, name: 'event', vt: 'u8', flags: ['r'], value: 0 }],
  };
  const remote = (gestures: Button['gestures']): Button => ({
    entity: 0x0102, seen: ['on', 'off'], bound_to: null, bound_group: null, bind_pending: false, gestures,
  });
  const at = (gesture: GestureName, target: number) =>
    ({ gesture, op: 'toggle' as const, target });

  it('goes into one device sheet when the keys in use all point at that device', () => {
    // A key with nothing on it is not in the snapshot at all, so four keys on one
    // device and two left alone is still "this device's remote".
    const items = gridItems(
      [device(0x0100, 'switch'), remoteEntity],
      [remote([at('on', 0x0100), at('off', 0x0100), at('up', 0x0100), at('down', 0x0100)])],
    );
    expect(items.map((i) => i.id)).toEqual([0x0100]);
  });

  it('keeps its own tile when its keys point at two different devices', () => {
    // It is nobody's remote in particular; hiding it in one of the two sheets would
    // make the other half of the remote unreachable.
    const items = gridItems(
      [device(0x0100, 'switch'), device(0x0101, 'switch'), remoteEntity],
      [remote([at('on', 0x0100), at('off', 0x0100), at('up', 0x0101), at('down', 0x0101)])],
    );
    expect(items.map((i) => i.id)).toEqual([0x0100, 0x0101, 0x0102]);
  });

  it('keeps its own tile when one of its keys applies a scene', () => {
    const items = gridItems(
      [device(0x0100, 'switch'), remoteEntity],
      [remote([at('on', 0x0100), { gesture: 'off', op: 'scene', scene: 'Night' }])],
    );
    expect(items.map((i) => i.id)).toEqual([0x0100, 0x0102]);
  });

  it('keeps its own tile when one of its keys switches a group', () => {
    // A group is not a device, so there is no sheet to put the remote in.
    const items = gridItems(
      [device(0x0100, 'switch'), remoteEntity],
      [remote([at('on', 0x0100), { gesture: 'off', op: 'toggle', group: 3 }])],
    );
    expect(items.map((i) => i.id)).toEqual([0x0100, 0x0102]);
  });
});
