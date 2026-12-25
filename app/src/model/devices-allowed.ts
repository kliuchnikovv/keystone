/**
 * The list of devices allowed into the home, as the Hub tab shows it.
 *
 * Pure: the screen asks what to draw, this answers. Which row is "this device"
 * is worked out here too, because the hub deliberately does not say — a
 * snapshot is one frame sent to every client, so a "current" flag in it would
 * be right for at most one of them.
 */
import type { AllowedDevice, PendingDevice } from '../protocol/messages';
import { agoText } from './devices';

export interface AllowedRow {
  /** The name a person gave it. */
  name: string;
  /** Four groups of four, as the hub prints it and the phone shows it. */
  fingerprint: string;
  /** What it is, in the words a person would use. */
  kindText: string;
  /** When the hub last heard from it, or null when it never has. */
  lastSeenText: string | null;
  /** The device this app is running on. */
  isThisDevice: boolean;
  /**
   * A browser tab. Its key lives in the browser's own storage, which anyone at
   * that computer can read, so it is not protected the way a phone's keychain
   * is. Worth saying out loud rather than implying by the word "browser".
   */
  lessProtected: boolean;
}

export interface PendingRow {
  fingerprint: string;
  kindText: string;
  lessProtected: boolean;
}

/**
 * `now` is passed in rather than read, so a test does not depend on the clock
 * and "2 minutes ago" cannot silently become "3 minutes ago" mid-suite.
 */
export function allowedRows(
  devices: AllowedDevice[],
  myFingerprint: string | null,
  now: number,
): AllowedRow[] {
  return devices.map((d) => ({
    name: d.name,
    fingerprint: d.fingerprint,
    kindText: d.kind === 'browser' ? 'Browser' : 'Phone',
    // last_seen is hub uptime seconds in some builds and 0 when never seen;
    // either way 0 means "nothing to say" rather than "1970".
    lastSeenText: d.last_seen > 0 ? agoText(d.last_seen * 1000, now) : null,
    isThisDevice: myFingerprint !== null && d.fingerprint === myFingerprint,
    lessProtected: d.kind === 'browser',
  }));
}

export function pendingRows(pending: PendingDevice[]): PendingRow[] {
  return pending.map((p) => ({
    fingerprint: p.fingerprint,
    kindText: p.kind === 'browser' ? 'Browser' : 'Phone',
    lessProtected: p.kind === 'browser',
  }));
}

/**
 * What to ask before taking a device away. Removing the one in your hand signs
 * it out of the home there and then, which is a different thing to do and has
 * to read as one — somebody clearing out an old phone should not discover
 * afterwards that they cleared out this one.
 */
export function revokeWarning(row: AllowedRow): string {
  return row.isThisDevice
    ? `Remove this device? It will be signed out of the home right away, and you will need to be let in again from another device.`
    : `Remove ${row.name}? It will lose access to the home at once.`;
}
