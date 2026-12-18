// Turning protocol values into text for people. Pure functions: no React, easy to test.
import type { AckStatus, Attr } from '../protocol/messages';
import { HubError } from '../protocol/client';
import { formatTemperature, type TemperatureUnit } from './temperature';

const LABELS: Record<string, string> = {
  on_off: 'Power',
  power_w: 'Power draw',
  energy_wh: 'Energy',
  brightness: 'Brightness',
  occupied: 'Presence',
  home: 'Home',
  temperature: 'Temperature',
  humidity: 'Humidity',
  illuminance: 'Light level',
  battery: 'Battery',
  contact: 'Contact',
  locked: 'Lock',
  position: 'Position',
  setpoint: 'Target temperature',
  mode: 'Mode',
  color_temp: 'Color temperature',
  color_xy: 'Color',
  event: 'Button',
};

/** Thermostat SystemMode values the hub models (same numbers in Zigbee and Matter). */
export const MODE_NAMES: Record<number, string> = { 0: 'Off', 1: 'Auto', 3: 'Cool', 4: 'Heat' };

/** Button events (hubproto attrs.hpp). A press is a pulse: N, then 0 again after ~0.4 s. */
export const EVENT_NAMES: Record<number, string> = {
  0: 'Idle',
  1: 'Pressed',
  2: 'Double press',
  3: 'Held',
  4: 'Released',
  5: 'On',
  6: 'Off',
  7: 'Brighter',
  8: 'Dimmer',
};

export function attrLabel(name: string): string {
  const known = LABELS[name];
  if (known) return known;
  const words = name.replace(/_/g, ' ');
  return words.charAt(0).toUpperCase() + words.slice(1);
}

export function formatEnergy(wh: number): string {
  return wh >= 1000 ? `${(wh / 1000).toFixed(2)} kWh` : `${wh} Wh`;
}

export function formatUptime(seconds: number): string {
  const d = Math.floor(seconds / 86400);
  const h = Math.floor((seconds % 86400) / 3600);
  const m = Math.floor((seconds % 3600) / 60);
  if (d > 0) return `${d}d ${h}h`;
  if (h > 0) return `${h}h ${m}m`;
  if (m > 0) return `${m}m`;
  return `${seconds}s`;
}

/** Brightness is 0..254 on the wire (Zigbee level); people think in percent. */
export function brightnessPercent(v: number): number {
  return Math.round((v / 254) * 100);
}

export function formatValue(a: Pick<Attr, 'name' | 'value'>, unit: TemperatureUnit = 'C'): string {
  const v = a.value;
  if (v === null) return '—';
  if (Array.isArray(v)) return `(${v[0]}, ${v[1]})`;
  switch (a.name) {
    case 'on_off':
      return v ? 'On' : 'Off';
    case 'power_w':
      return `${v} W`;
    case 'energy_wh':
      return formatEnergy(Number(v));
    case 'brightness':
      return `${brightnessPercent(Number(v))} %`;
    case 'occupied':
      return v ? 'Occupied' : 'Clear';
    case 'home':
      return v ? 'At home' : 'Away';
    case 'temperature':
    case 'setpoint':
      return formatTemperature(Number(v) / 10, unit); // SPEC §6.2: int16 in 0.1 °C
    case 'humidity':
      return `${(Number(v) / 10).toFixed(0)} %`; // u16 in 0.1 %
    case 'illuminance':
      return `${v} lx`;
    case 'battery':
      return `${v} %`;
    case 'contact':
      return v ? 'Closed' : 'Open'; // true = closed (Matter BooleanState)
    case 'color_temp':
      return `${Math.round(1_000_000 / Math.max(1, Number(v)))} K`; // mireds -> kelvin
    case 'mode':
      return MODE_NAMES[Number(v)] ?? String(v);
    case 'event':
      return EVENT_NAMES[Number(v)] ?? String(v);
  }
  if (typeof v === 'boolean') return v ? 'Yes' : 'No';
  return String(v);
}

/** A message for a command that completed but not successfully; null when it is fine. */
export function describeAck(status: AckStatus): string | null {
  switch (status) {
    case 'ok':
      return null;
    case 'unreachable':
      return 'The device is unreachable';
    case 'fail':
      return 'The device refused the command';
    case 'unsupported':
      return 'The device does not support this';
    case 'timeout':
      return 'The device did not answer';
  }
}

/** A message for a command/request that failed outright. */
export function describeError(e: unknown): string {
  if (e instanceof HubError) {
    // The hub often packs a real reason into `message` (e.g. "the Matter
    // co-processor is not reachable"). Tack it on when it is a different
    // string from the code itself, so the banner is useful, not just terse.
    const detail = e.message && e.message !== e.code ? ` — ${e.message}` : '';
    switch (e.code) {
      case 'disconnected':
        return 'Not connected to the hub';
      case 'closed':
        return 'Connection closed';
      case 'timeout':
        return `The hub did not answer in time${detail}`;
      case 'read_only':
        return "This value can't be changed";
      case 'bad_args':
        return e.message && e.message !== 'bad_args' ? `Invalid value: ${e.message}` : 'Invalid value';
      case 'not_found':
        return 'That device no longer exists';
      case 'table_full':
        return 'The hub has no room for more';
      case 'unsupported':
        return `The hub does not support this yet${detail}`;
      case 'internal':
        // Without a message, "internal" is uselessly vague; with one it is often clear
        // enough to act on ("the Matter co-processor is not reachable"). HubError's own
        // constructor defaults message to the code, so treat an echo of the code as "none".
        // The hub also uses `internal: "busy, retry"` for queue backpressure — HubClient
        // retries that once silently, so this banner only shows when the retry also lost.
        if (/^busy/i.test(e.message)) return 'The hub is busy, try again';
        return detail ? `The hub: ${e.message}` : 'The hub had an internal error';
      case 'busy':
        return detail ? `The hub is busy — ${e.message}` : 'The hub is busy, try again';
      default:
        return `The hub reported: ${e.code}${detail}`;
    }
  }
  return e instanceof Error ? e.message : 'Something went wrong';
}
