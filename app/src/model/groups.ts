// Groups: several devices treated as one thing. The hub owns the group; this is what the
// app has to work out for itself — how much of it is on, which room it belongs in, and
// which devices it stands for in the grid.
import type { Entity, Group } from '../protocol/messages';
import { isApplianceGlyph } from './purposes';
import type { GlyphName } from '../ui/Glyph';

export type { Group };

/** What the hub believes a group is doing. `unknown` is members it has no value for —
 *  counted as on, because that is what the hub does when it decides which way a toggle
 *  goes (docs/app-protocol.md §5, `group.apply`). The tile and the tap must agree. */
export function groupState(g: Group, entities: Entity[]): { on: number; total: number; unknown: number } {
  let on = 0;
  let total = 0;
  let unknown = 0;
  for (const id of g.members) {
    const e = entities.find((x) => x.id === id);
    if (e === undefined) continue;  // the hub has dropped it; it is not part of the picture
    total += 1;
    const sw = e.attrs.find((a) => a.name === 'on_off');
    if (sw === undefined || sw.value === null || sw.value === undefined) {
      unknown += 1;
      on += 1;
      continue;
    }
    if (sw.value === true) on += 1;
  }
  return { on, total, unknown };
}

export function groupSummary(g: Group, entities: Entity[]): string {
  const { on, total } = groupState(g, entities);
  if (total === 0) return 'nothing in it';
  return `${on} of ${total} on`;
}

/** The groups a person made. One that belongs to a remote's key is not a thing on screen. */
export function visibleGroups(groups: Group[]): Group[] {
  return groups.filter((g) => g.visible);
}

export function groupsIn(room: string | null, groups: Group[]): Group[] {
  // An unset room reaches us as null from the hub and as "" from an older build or a cache
  // written by one. No room bucket is called "", so a group with that value would be drawn
  // nowhere at all while its members are already gone from the grid.
  return visibleGroups(groups).filter((g) => (g.room === '' ? null : (g.room ?? null)) === room);
}

/** Devices that a visible group already stands for: the grid leaves them out, or the same
 *  thing is on screen twice. A group that belongs to a key hides nothing — nobody sees it. */
export function hiddenByGroups(groups: Group[]): Set<number> {
  const out = new Set<number>();
  for (const g of visibleGroups(groups)) {
    for (const id of g.members) out.add(id);
  }
  return out;
}

export interface GroupDraft {
  id?: number;
  name?: string;
  room?: string | null;
  /** What the group is. Left out, the hub keeps what it had; null takes the picture off. */
  icon?: string | null;
  visible?: boolean;
  members: number[];
}

/** The args of `group.put`. A group that belongs to a key carries no name: the hub only
 *  demands one from a group a person can see. `icon` only travels when the draft mentions
 *  it — the hub keeps the group's own when the request is silent, so renaming a group does
 *  not take its picture away. */
export function groupPutRequest(d: GroupDraft): Record<string, unknown> {
  const visible = d.visible ?? true;
  const args: Record<string, unknown> = { visible, members: d.members };
  if (d.id !== undefined) args.id = d.id;
  if (visible && d.name !== undefined) args.name = d.name;
  if (d.room !== undefined && d.room !== null && d.room !== '') args.room = d.room;
  if (d.icon !== undefined) args.icon = d.icon;
  return args;
}

/** The glyph a group is drawn with: what the person chose, else the general group mark. */
export function groupIcon(g: Pick<Group, 'icon'>): GlyphName {
  return isApplianceGlyph(g.icon) ? g.icon : 'group';
}
