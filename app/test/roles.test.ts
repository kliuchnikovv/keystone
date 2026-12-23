import { describe, expect, it } from 'vitest';
import { ROLES, roleDef, rolesByGroup, validRoleSlug } from '../src/model/roles';
import { deviceIcon, deviceLabel, deviceTitle, entityIcon, entityLabel } from '../src/model/devices';
import type { Entity } from '../src/protocol/messages';

const plug = (role: string | null, name: string | null = null): Entity => ({
  id: 0x0100,
  name,
  room: null,
  role,
  chip: 1,
  device: 'switch',
  attrs: [],
});

describe('the dictionary of appliances', () => {
  it('only holds slugs the hub will accept', () => {
    for (const r of ROLES) expect(validRoleSlug(r.slug), r.slug).toBe(true);
  });

  it('has no duplicate slug and no empty label', () => {
    const slugs = ROLES.map((r) => r.slug);
    expect(new Set(slugs).size).toBe(slugs.length);
    for (const r of ROLES) expect(r.label.length).toBeGreaterThan(0);
  });

  it('groups the appliances for the sheet, in a fixed order', () => {
    const groups = rolesByGroup();
    expect(groups.map((g) => g.group)).toEqual(['light', 'climate', 'kitchen', 'cleaning', 'media', 'other']);
    // Every role appears exactly once across the groups.
    expect(groups.flatMap((g) => g.roles).length).toBe(ROLES.length);
  });

  it('agrees with the hub about what a slug may look like', () => {
    expect(validRoleSlug('kettle')).toBe(true);
    expect(validRoleSlug('string_lights')).toBe(true);
    expect(validRoleSlug('Kettle')).toBe(false);
    expect(validRoleSlug('string lights')).toBe(false);
    expect(validRoleSlug('string-lights')).toBe(false);
    expect(validRoleSlug('2fan')).toBe(false);
    expect(validRoleSlug('')).toBe(false);
    expect(validRoleSlug('abcdefghijklmno')).toBe(true);   // 15
    expect(validRoleSlug('abcdefghijklmnop')).toBe(false);  // 16
  });
});

describe('what a device is used for decides the icon and the words', () => {
  it('draws the appliance, not the plug', () => {
    expect(entityIcon(plug('kettle'))).toBe('kettle');
    expect(entityLabel(plug('kettle'))).toBe('Kettle');
    expect(entityIcon(plug('string_lights'))).toBe('stringLights');
    expect(entityLabel(plug('string_lights'))).toBe('String lights');
  });

  it('falls back to the device type when there is no role', () => {
    expect(entityIcon(plug(null))).toBe(deviceIcon('switch'));
    expect(entityLabel(plug(null))).toBe(deviceLabel('switch'));
  });

  it('treats a role it does not know as no role at all', () => {
    // A newer hub (or another app) can hold a slug this build never heard of; the
    // device must still be drawn, not vanish.
    expect(roleDef('fusion_reactor')).toBeUndefined();
    expect(entityIcon(plug('fusion_reactor'))).toBe(deviceIcon('switch'));
    expect(entityLabel(plug('fusion_reactor'))).toBe(deviceLabel('switch'));
  });

  it('names an unnamed device after what it is used for', () => {
    expect(deviceTitle(plug('kettle'))).toBe('Kettle 0x0100');
    expect(deviceTitle(plug(null))).toBe('Plug 0x0100');
    // A name the person gave always wins.
    expect(deviceTitle(plug('kettle', 'Tea'))).toBe('Tea');
  });
});
