// What a device is for: the set of purposes, their words, and the slug rule the
// hub enforces (core/entity_icons.hpp::valid_icon_slug).
import { describe, expect, it } from 'vitest';
import { APPLIANCE_GLYPHS, APPLIANCE_SLUGS, isApplianceGlyph } from '../src/ui/applianceGlyphs';
import {
  PURPOSES,
  PURPOSE_CATEGORIES,
  UNLISTED_SLUGS,
  purposeLabel,
  purposeOf,
  purposesIn,
  searchPurposes,
} from '../src/model/purposes';
import { deviceIcon, entityIcon } from '../src/model/devices';
import type { Entity } from '../src/protocol/messages';

const entity = (device: string, icon?: string | null): Entity => ({
  id: 0x100, name: null, room: null, icon: icon ?? null, chip: 1, device, attrs: [],
});

describe('the glyphs we ship', () => {
  it('every one is a slug the hub would accept', () => {
    // a-z first, then a-z 0-9 and '-', no trailing dash, at most 15 bytes.
    for (const slug of APPLIANCE_SLUGS) {
      expect(slug, slug).toMatch(/^[a-z][a-z0-9-]{0,14}$/);
      expect(slug.endsWith('-'), slug).toBe(false);
    }
  });

  it('every one draws something', () => {
    for (const slug of APPLIANCE_SLUGS) {
      const paths = APPLIANCE_GLYPHS[slug];
      expect(paths.length, slug).toBeGreaterThan(0);
      for (const d of paths) expect(d, slug).toMatch(/^[Mm]/);
    }
  });

  it('every one is offered in the picker — a glyph nobody can pick is dead weight', () => {
    expect(UNLISTED_SLUGS).toEqual([]);
  });

  it('is offered exactly once, under one of the categories', () => {
    const seen = new Set<string>();
    for (const p of PURPOSES) {
      expect(seen.has(p.slug), p.slug).toBe(false);
      seen.add(p.slug);
      expect(PURPOSE_CATEGORIES).toContain(p.category);
      expect(p.label.length).toBeGreaterThan(0);
    }
    expect(PURPOSE_CATEGORIES.flatMap(purposesIn)).toHaveLength(PURPOSES.length);
  });
});

describe('finding a purpose', () => {
  it('matches the name, the slug and the words around it', () => {
    expect(searchPurposes('kett').map((p) => p.slug)).toEqual(['kettle']);
    // "fairy lights" is what a person calls a garland.
    expect(searchPurposes('fairy').map((p) => p.slug)).toEqual(['garland']);
    expect(searchPurposes('air').map((p) => p.slug)).toContain('air-purifier');
    expect(searchPurposes('  ').length).toBe(PURPOSES.length);
    expect(searchPurposes('zzz')).toEqual([]);
  });

  it('says what a purpose is called, and shows an unknown one as it came', () => {
    expect(purposeLabel('kettle')).toBe('Kettle');
    expect(purposeLabel('sous-vide')).toBe('sous-vide');
    expect(purposeOf('kettle')?.category).toBe('Kitchen');
    expect(purposeOf(null)).toBeUndefined();
  });
});

describe('which icon a device gets', () => {
  it('takes what the person said it is', () => {
    expect(entityIcon(entity('switch', 'kettle'))).toBe('kettle');
    expect(entityIcon(entity('light', 'garland'))).toBe('garland');
  });

  it('falls back to the device type when nobody said', () => {
    expect(entityIcon(entity('switch'))).toBe('plug');
    expect(entityIcon(entity('light'))).toBe('light');
    expect(entityIcon(entity('nonesuch'))).toBe('chip');
    expect(deviceIcon('switch')).toBe('plug');
  });

  it('falls back when a newer app chose a purpose this build cannot draw', () => {
    expect(isApplianceGlyph('sous-vide')).toBe(false);
    expect(entityIcon(entity('switch', 'sous-vide'))).toBe('plug');
  });
});
