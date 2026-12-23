import { describe, expect, it } from 'vitest';
import {
  isKeystoneSetupAdvert,
  KEYSTONE_SETUP_SERVICE_UUID,
  parseBleApplyStatus,
  parseBleHubInfo,
  parseBleScanFrame,
} from '../src/native/bleSetup';

describe('bleSetup helpers', () => {
  it('matches Keystone setup advertisements by service UUID or name', () => {
    expect(
      isKeystoneSetupAdvert({
        id: '1',
        rssi: -50,
        name: null,
        serviceUuids: [KEYSTONE_SETUP_SERVICE_UUID],
        serviceData: {},
        manufacturerData: {},
      }),
    ).toBe(true);
    expect(
      isKeystoneSetupAdvert({
        id: '2',
        rssi: -50,
        name: 'Keystone-48C0',
        serviceUuids: [],
        serviceData: {},
        manufacturerData: {},
      }),
    ).toBe(true);
    expect(
      isKeystoneSetupAdvert({
        id: '3',
        rssi: -50,
        name: 'OtherDevice',
        serviceUuids: ['fff6'],
        serviceData: {},
        manufacturerData: {},
      }),
    ).toBe(false);
  });

  it('parses hub info, scan frames, and apply status', () => {
    expect(parseBleHubInfo('{"model":"keystone","fw":"1.0","mac":"C4:9E:7E:3B:48:C0","name":"Keystone-48C0","fp":"AA:BB"}')).toEqual({
      model: 'keystone',
      fw: '1.0',
      mac: 'C4:9E:7E:3B:48:C0',
      name: 'Keystone-48C0',
      fp: 'AA:BB',
    });
    expect(parseBleScanFrame('{"frame":0,"last":true,"nets":[{"ssid":"Home","rssi":-45,"sec":"wpa2"}]}')).toEqual({
      frame: 0,
      last: true,
      nets: [{ ssid: 'Home', rssi: -45, sec: 'wpa2' }],
    });
    expect(parseBleApplyStatus('{"state":"joining"}')).toEqual({ state: 'joining' });
    expect(parseBleApplyStatus('{"state":"ok","ip":"192.168.0.33","token":"existing-token"}')).toEqual({
      state: 'ok',
      ip: '192.168.0.33',
      token: 'existing-token',
    });
    expect(parseBleHubInfo('{"model":"keystone","name":"Keystone-48C0","fp":"AA:BB","ssid":"MyWiFi"}')).toEqual({
      model: 'keystone',
      fw: '',
      mac: '',
      name: 'Keystone-48C0',
      fp: 'AA:BB',
      ssid: 'MyWiFi',
    });
    expect(parseBleApplyStatus('{"state":"failed","error":"bad password"}')).toEqual({
      state: 'failed',
      error: 'bad password',
    });
    expect(parseBleHubInfo('bad')).toBeNull();
  });
});
