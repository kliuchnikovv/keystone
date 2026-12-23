// Helpers for Keystone BLE hub onboarding (service 8e4f0001-7d68-4a0e-aa1c-5d39ba6bb870).
// Matches core/include/core/ble_onboarding.hpp and firmware/brain-s3/main/ble_setup.cpp.
import type { NativeBleAdvertisement } from './types';

export const KEYSTONE_SETUP_SERVICE_UUID = '8e4f0001-7d68-4a0e-aa1c-5d39ba6bb870';

export interface BleHubInfo {
  model: string;
  fw: string;
  mac: string;
  name: string;
  fp: string;
  /** Current Wi-Fi SSID if the hub is already connected to a network. */
  ssid?: string;
}

export interface BleWifiNetwork {
  ssid: string;
  rssi: number;
  sec: string;
}

export interface BleScanFrame {
  frame: number;
  last: boolean;
  nets: BleWifiNetwork[];
}

export type BleApplyStatus =
  | { state: 'joining' }
  | { state: 'ok'; ip?: string; name?: string; token?: string }
  | { state: 'failed'; error: string };

/** True when a BLE advertisement belongs to a Keystone hub in setup mode. */
export function isKeystoneSetupAdvert(ad: NativeBleAdvertisement): boolean {
  if (ad.serviceUuids.some((u) => u.toLowerCase() === KEYSTONE_SETUP_SERVICE_UUID)) return true;
  if (ad.name && ad.name.startsWith('Keystone-')) return true;
  return false;
}

export function parseBleHubInfo(raw: string): BleHubInfo | null {
  try {
    const o = JSON.parse(raw) as Record<string, unknown>;
    return {
      model: typeof o.model === 'string' ? o.model : 'keystone',
      fw: typeof o.fw === 'string' ? o.fw : '',
      mac: typeof o.mac === 'string' ? o.mac : '',
      name: typeof o.name === 'string' ? o.name : '',
      fp: typeof o.fp === 'string' ? o.fp : '',
      ...(typeof o.ssid === 'string' && o.ssid.length > 0 ? { ssid: o.ssid } : {}),
    };
  } catch {
    return null;
  }
}

export function parseBleScanFrame(raw: string): BleScanFrame | null {
  try {
    const o = JSON.parse(raw) as Record<string, unknown>;
    const frame = typeof o.frame === 'number' ? o.frame : 0;
    const last = o.last === true;
    const netsRaw = Array.isArray(o.nets) ? o.nets : [];
    const nets: BleWifiNetwork[] = [];
    for (const item of netsRaw) {
      if (!item || typeof item !== 'object') continue;
      const n = item as Record<string, unknown>;
      if (typeof n.ssid !== 'string' || n.ssid.length === 0) continue;
      nets.push({
        ssid: n.ssid,
        rssi: typeof n.rssi === 'number' ? n.rssi : -90,
        sec: typeof n.sec === 'string' ? n.sec : 'wpa2',
      });
    }
    return { frame, last, nets };
  } catch {
    return null;
  }
}

export function parseBleApplyStatus(raw: string): BleApplyStatus | null {
  try {
    const o = JSON.parse(raw) as Record<string, unknown>;
    if (o.state === 'joining') return { state: 'joining' };
    if (o.state === 'ok') {
      return {
        state: 'ok',
        ...(typeof o.ip === 'string' ? { ip: o.ip } : {}),
        ...(typeof o.name === 'string' ? { name: o.name } : {}),
        ...(typeof o.token === 'string' && o.token.length >= 8 ? { token: o.token } : {}),
      };
    }
    if (o.state === 'failed') {
      return { state: 'failed', error: typeof o.error === 'string' ? o.error : 'Setup failed' };
    }
    return null;
  } catch {
    return null;
  }
}
