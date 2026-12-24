// What a device is for, as the person sees it.
//
// A smart socket is a socket to the radio; to the person it is the kettle, the
// Christmas lights or the heater. The hub stores that choice as a slug
// (core/entity_icons.hpp) and says nothing about what it means: the words and the
// grouping here are the app's, so the set can grow without touching the firmware.
//
// The pictures live in ../ui/applianceGlyphs.ts (generated from app/glyphs/*.svg);
// this file says what each one is called and where it sits in the picker.
import { APPLIANCE_SLUGS, isApplianceGlyph, type ApplianceGlyph } from '../ui/applianceGlyphs';

export type PurposeCategory = 'Light' | 'Heat & air' | 'Kitchen' | 'Household' | 'Electronics' | 'Other';

export interface Purpose {
  slug: ApplianceGlyph;
  label: string;
  category: PurposeCategory;
  /** Extra words the search box should match ("fairy lights" finds the garland). */
  keywords?: string;
}

/** Every purpose the app offers, in the order the picker shows them. */
export const PURPOSES: Purpose[] = [
  { slug: 'lamp', label: 'Lamp', category: 'Light', keywords: 'floor light table' },
  { slug: 'lamp-wall', label: 'Wall light', category: 'Light', keywords: 'sconce' },
  { slug: 'bulb', label: 'Bulb', category: 'Light' },
  { slug: 'led-strip', label: 'LED strip', category: 'Light', keywords: 'tape backlight' },
  { slug: 'garland', label: 'String lights', category: 'Light', keywords: 'garland fairy christmas' },
  { slug: 'christmas-tree', label: 'Christmas tree', category: 'Light', keywords: 'new year' },

  { slug: 'heater', label: 'Heater', category: 'Heat & air', keywords: 'radiator convector oil' },
  { slug: 'air-conditioner', label: 'Air conditioner', category: 'Heat & air', keywords: 'ac cooling split' },
  { slug: 'fan', label: 'Fan', category: 'Heat & air', keywords: 'ventilator' },
  { slug: 'humidifier', label: 'Humidifier', category: 'Heat & air', keywords: 'steam moisture' },
  { slug: 'air-purifier', label: 'Air purifier', category: 'Heat & air', keywords: 'filter hepa' },
  { slug: 'boiler', label: 'Water heater', category: 'Heat & air', keywords: 'boiler tank' },

  { slug: 'kettle', label: 'Kettle', category: 'Kitchen', keywords: 'tea water' },
  { slug: 'coffee-maker', label: 'Coffee maker', category: 'Kitchen', keywords: 'espresso' },
  { slug: 'toaster', label: 'Toaster', category: 'Kitchen', keywords: 'bread' },
  { slug: 'multicooker', label: 'Multicooker', category: 'Kitchen', keywords: 'slow cooker pot rice' },
  { slug: 'blender', label: 'Blender', category: 'Kitchen', keywords: 'mixer juicer' },
  { slug: 'microwave', label: 'Microwave', category: 'Kitchen' },
  { slug: 'stove', label: 'Stove', category: 'Kitchen', keywords: 'oven cooker hob' },
  { slug: 'fridge', label: 'Fridge', category: 'Kitchen', keywords: 'freezer refrigerator' },
  { slug: 'dishwasher', label: 'Dishwasher', category: 'Kitchen' },

  { slug: 'washing-machine', label: 'Washing machine', category: 'Household', keywords: 'laundry dryer' },
  { slug: 'iron', label: 'Iron', category: 'Household', keywords: 'ironing' },
  { slug: 'vacuum', label: 'Vacuum', category: 'Household', keywords: 'hoover robot cleaner' },
  { slug: 'bathroom', label: 'Bathroom', category: 'Household', keywords: 'bath towel heater' },

  { slug: 'tv', label: 'TV', category: 'Electronics', keywords: 'television' },
  { slug: 'speaker', label: 'Speaker', category: 'Electronics', keywords: 'audio music hi-fi' },
  { slug: 'computer', label: 'Computer', category: 'Electronics', keywords: 'desktop pc monitor' },
  { slug: 'laptop', label: 'Laptop', category: 'Electronics', keywords: 'notebook' },
  { slug: 'printer', label: 'Printer', category: 'Electronics', keywords: 'scanner 3d' },
  { slug: 'router', label: 'Router', category: 'Electronics', keywords: 'wifi modem internet' },
  { slug: 'server', label: 'Server', category: 'Electronics', keywords: 'nas homelab' },
  { slug: 'game-console', label: 'Game console', category: 'Electronics', keywords: 'playstation xbox' },
  { slug: 'phone-charger', label: 'Phone charger', category: 'Electronics', keywords: 'usb power' },

  { slug: 'aquarium', label: 'Aquarium', category: 'Other', keywords: 'fish tank' },
  { slug: 'watering', label: 'Plants', category: 'Other', keywords: 'watering grow light' },
  { slug: 'pet-feeder', label: 'Pet feeder', category: 'Other', keywords: 'cat dog' },
  { slug: 'workshop', label: 'Workshop', category: 'Other', keywords: 'tools bench machine' },
  { slug: 'soldering-iron', label: 'Soldering iron', category: 'Other', keywords: 'solder station' },
  { slug: 'car-charger', label: 'Car charger', category: 'Other', keywords: 'ev electric vehicle' },
];

/** The categories in the order the picker shows them, each with its purposes. */
export const PURPOSE_CATEGORIES: PurposeCategory[] = [
  'Light', 'Heat & air', 'Kitchen', 'Household', 'Electronics', 'Other',
];

const BY_SLUG = new Map(PURPOSES.map((p) => [p.slug, p]));

/** Every glyph we ship has to be offered, or it is dead weight in the bundle. */
export const UNLISTED_SLUGS: string[] = APPLIANCE_SLUGS.filter((s) => !BY_SLUG.has(s));

/** What to call a purpose. An unknown slug (a newer app set it, this build has no
 * glyph for it) is shown as it came rather than hidden: the person can still see
 * that the device has one and change it. */
export function purposeLabel(slug: string): string {
  return BY_SLUG.get(slug as ApplianceGlyph)?.label ?? slug;
}

export function purposeOf(slug: string | null | undefined): Purpose | undefined {
  return slug == null ? undefined : BY_SLUG.get(slug as ApplianceGlyph);
}

/** Can this build draw the purpose the hub reported? */
export { isApplianceGlyph };

/** The purposes a search box query matches: by name, by slug, by the extra words. */
export function searchPurposes(query: string): Purpose[] {
  const q = query.trim().toLowerCase();
  if (q === '') return PURPOSES;
  return PURPOSES.filter(
    (p) =>
      p.label.toLowerCase().includes(q) ||
      p.slug.includes(q) ||
      (p.keywords ?? '').includes(q),
  );
}

/** The purposes of one category, in order. */
export function purposesIn(category: PurposeCategory): Purpose[] {
  return PURPOSES.filter((p) => p.category === category);
}
