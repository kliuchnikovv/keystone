// When did each device last report something?
// The hub does not put timestamps on the wire, so the app remembers: a value that
// changed was reported just now. The button's `event` pulse is a press.
import { useEffect, useRef, useState } from 'react';
import type { Entity, Value } from '../protocol/messages';

/** The attribute id of a button press (`event`). */
const EVENT_ATTR = 0x60;

export interface Activity {
  /** When the device's values last changed (client clock, ms). */
  updatedAt: Map<number, number>;
  /** When the button was last pressed (client clock, ms). */
  pressedAt: Map<number, number>;
  /** Which code that press was — the `event` enum, never the 0 that ends the pulse. */
  lastEvent: Map<number, number>;
}

function sameValue(a: Value | undefined, b: Value | undefined): boolean {
  if (Array.isArray(a) && Array.isArray(b)) return a.length === b.length && a.every((x, i) => x === b[i]);
  return a === b;
}

function valuesOf(e: Entity): Map<number, Value> {
  const m = new Map<number, Value>();
  for (const a of e.attrs) m.set(a.id, a.value);
  return m;
}

function hasAnyValue(values: Map<number, Value>): boolean {
  for (const v of values.values()) {
    if (v !== null && v !== undefined) return true;
  }
  return false;
}

export function useEntityActivity(entities: Entity[], knownAt?: number | null): Activity {
  const prev = useRef(new Map<number, Map<number, Value>>());
  const updatedAt = useRef(new Map<number, number>());
  const pressedAt = useRef(new Map<number, number>());
  const lastEvent = useRef(new Map<number, number>());
  const [, bump] = useState(0);

  useEffect(() => {
    const now = Date.now();
    let changed = false;
    for (const e of entities) {
      const before = prev.current.get(e.id);
      const current = valuesOf(e);
      if (before === undefined) {
        // First sight: only record a timestamp if the entity already has at least
        // one non-null reading — an uninitialized sleepy sensor has never updated yet.
        prev.current.set(e.id, current);
        if (hasAnyValue(current)) {
          updatedAt.current.set(e.id, knownAt ?? now);
          changed = true;
        }
        continue;
      }
      if (!hasAnyValue(current)) {
        if (updatedAt.current.delete(e.id)) changed = true;
        prev.current.set(e.id, current);
        continue;
      }
      for (const [id, v] of current) {
        if (v !== null && v !== undefined && !sameValue(before.get(id), v)) {
          changed = true;
          updatedAt.current.set(e.id, now);
          // A press is a pulse: the code, then 0 again about 0.4 s later. The 0 is the end
          // of the press, not another one — counting it would say "pressed" twice for one
          // press, and four times for a double, which is exactly what the setup screen is
          // meant to disentangle.
          if (id === EVENT_ATTR && typeof v === 'number' && v !== 0) {
            pressedAt.current.set(e.id, now);
            lastEvent.current.set(e.id, v);
          }
          break;
        }
      }
      prev.current.set(e.id, current);
    }
    if (changed) bump((n) => n + 1);
  }, [entities, knownAt]);

  return { updatedAt: updatedAt.current, pressedAt: pressedAt.current, lastEvent: lastEvent.current };
}
