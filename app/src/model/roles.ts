// What a socket is used for: the dictionary of appliances the app can draw.
//
// A plug is not an appliance. The hub only learns what the radio says — On/Off plus
// metering makes a `switch` — but the socket by the tree is the Christmas lights and
// the one in the kitchen is the kettle, and that is what a person looks for on a grid
// of tiles. The hub stores the slug the person picked (`role` on the entity) and checks
// only its shape; the words and the glyph live here, so a new appliance is an app
// release and not a hub reflash.
//
// A role the app does not know (an older app, a newer hub) reads as no role at all:
// the device keeps the icon of its device type. That is why every lookup falls back
// instead of throwing.
import type { GlyphName } from '../ui/Glyph';

export interface RoleDef {
  /** What travels on the wire: 1..15 of [a-z0-9_], starting with a letter. */
  slug: string;
  /** What the person reads. */
  label: string;
  glyph: GlyphName;
  group: RoleGroup;
}

export type RoleGroup = 'light' | 'climate' | 'kitchen' | 'cleaning' | 'media' | 'other';

export const ROLE_GROUP_LABELS: Record<RoleGroup, string> = {
  light: 'Light',
  climate: 'Climate',
  kitchen: 'Kitchen',
  cleaning: 'Laundry & cleaning',
  media: 'Media & desk',
  other: 'Other',
};

/** The appliances people actually put on a plug. Short enough to fit one sheet. */
export const ROLES: RoleDef[] = [
  { slug: 'lamp', label: 'Lamp', glyph: 'lamp', group: 'light' },
  { slug: 'string_lights', label: 'String lights', glyph: 'stringLights', group: 'light' },
  { slug: 'night_light', label: 'Night light', glyph: 'light', group: 'light' },

  { slug: 'fan', label: 'Fan', glyph: 'fan', group: 'climate' },
  { slug: 'heater', label: 'Heater', glyph: 'heater', group: 'climate' },
  { slug: 'air_conditioner', label: 'Air conditioner', glyph: 'airConditioner', group: 'climate' },
  { slug: 'humidifier', label: 'Humidifier', glyph: 'humidifier', group: 'climate' },
  { slug: 'air_purifier', label: 'Air purifier', glyph: 'airPurifier', group: 'climate' },

  { slug: 'kettle', label: 'Kettle', glyph: 'kettle', group: 'kitchen' },
  { slug: 'coffee', label: 'Coffee maker', glyph: 'coffee', group: 'kitchen' },
  { slug: 'fridge', label: 'Fridge', glyph: 'fridge', group: 'kitchen' },
  { slug: 'microwave', label: 'Microwave', glyph: 'microwave', group: 'kitchen' },
  { slug: 'dishwasher', label: 'Dishwasher', glyph: 'dishwasher', group: 'kitchen' },
  { slug: 'oven', label: 'Oven', glyph: 'oven', group: 'kitchen' },

  { slug: 'washer', label: 'Washing machine', glyph: 'washer', group: 'cleaning' },
  { slug: 'dryer', label: 'Dryer', glyph: 'dryer', group: 'cleaning' },
  { slug: 'iron', label: 'Iron', glyph: 'iron', group: 'cleaning' },
  { slug: 'vacuum', label: 'Vacuum', glyph: 'vacuum', group: 'cleaning' },

  { slug: 'tv', label: 'TV', glyph: 'tv', group: 'media' },
  { slug: 'speaker', label: 'Speaker', glyph: 'speaker', group: 'media' },
  { slug: 'console', label: 'Game console', glyph: 'console', group: 'media' },
  { slug: 'computer', label: 'Computer', glyph: 'computer', group: 'media' },
  { slug: 'printer', label: 'Printer', glyph: 'printer', group: 'media' },
  { slug: 'router', label: 'Router', glyph: 'router', group: 'media' },
  { slug: 'charger', label: 'Charger', glyph: 'bolt', group: 'media' },

  { slug: 'aquarium', label: 'Aquarium', glyph: 'aquarium', group: 'other' },
  { slug: 'pump', label: 'Pump', glyph: 'pump', group: 'other' },
  { slug: 'boiler', label: 'Boiler', glyph: 'boiler', group: 'other' },
  { slug: 'plants', label: 'Plants', glyph: 'plants', group: 'other' },
  { slug: 'tools', label: 'Tools', glyph: 'tools', group: 'other' },
  { slug: 'socket', label: 'Socket', glyph: 'plug', group: 'other' },
];

const BY_SLUG = new Map(ROLES.map((r) => [r.slug, r]));

/** The role, or undefined when this app does not know the slug the hub sent. */
export function roleDef(slug: string | null | undefined): RoleDef | undefined {
  if (slug === null || slug === undefined) return undefined;
  return BY_SLUG.get(slug);
}

/** The roles, in the order the sheet shows them: by group, groups in a fixed order. */
export function rolesByGroup(): { group: RoleGroup; label: string; roles: RoleDef[] }[] {
  const order: RoleGroup[] = ['light', 'climate', 'kitchen', 'cleaning', 'media', 'other'];
  return order
    .map((group) => ({
      group,
      label: ROLE_GROUP_LABELS[group],
      roles: ROLES.filter((r) => r.group === group),
    }))
    .filter((g) => g.roles.length > 0);
}

/** What the hub will accept as a slug — the same rule as core/app_requests.hpp. */
export function validRoleSlug(slug: string): boolean {
  return /^[a-z][a-z0-9_]{0,14}$/.test(slug);
}
