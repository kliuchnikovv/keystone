import { describe, expect, it } from 'vitest';
import { encodeHubInvite, parseHubInvite } from '../src/model/hubInvite';

const FP = 'D7:C0:8E:E0:28:AA:C6:DE:7C:D8:F2:90:62:5F:08:A7:84:34:41:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE';

describe('hub invite QR codec', () => {
  it('round-trips a TLS hub invite with fingerprint', () => {
    const qr = encodeHubInvite({ url: 'wss://192.168.0.33:8443/ws', token: 'secret-token-123', fingerprint: FP });
    expect(qr.startsWith('keystone:')).toBe(true);
    expect(parseHubInvite(qr)).toEqual({
      url: 'wss://192.168.0.33:8443/ws',
      token: 'secret-token-123',
      fingerprint: FP,
    });
  });

  it('round-trips a relay invite without fingerprint', () => {
    const qr = encodeHubInvite({ url: 'wss://relay.example.com/client/home', token: 'secret-token-123' });
    expect(parseHubInvite(qr)).toEqual({
      url: 'wss://relay.example.com/client/home',
      token: 'secret-token-123',
    });
  });

  it('rejects unrelated or invalid QR codes', () => {
    expect(parseHubInvite('MT:Y.K9042C00KA0648G00')).toBeNull();
    expect(parseHubInvite('keystone:not-json')).toBeNull();
    expect(parseHubInvite('keystone:{"v":2,"u":"wss://x/ws","t":"12345678"}')).toBeNull();
    expect(parseHubInvite('keystone:{"v":1,"u":"wss://x/ws","t":"short"}')).toBeNull();
    expect(parseHubInvite('keystone:{"v":1,"u":"wss://x/ws","t":"12345678","f":"bad"}')).toBeNull();
  });
});
