import { describe, expect, it } from 'vitest';
import { x25519 } from '@noble/curves/ed25519.js';
import { NoiseSession } from '../src/protocol/noise';

// The same published vectors the firmware checks itself against
// (core/test/noise_vectors.hpp), from the snow project's cacophony.txt. Every
// byte below was produced by somebody else's Noise, so an implementation that
// reproduces them is interoperable — not merely self-consistent. And because
// the hub checks itself against the same bytes, the two cannot drift apart.
const V = {
  prologue: '4a6f686e2047616c74',
  initStatic: 'e61ef9919cde45dd5f82166404bd08e38bceb5dfdfded0a34c8df7ed542214d1',
  initEphemeral: '893e28b9dc6ca8d611ab664754b8ceb7bac5117349a4439a6b0569da977c464a',
  initRemoteStatic: '31e0303fd6418d2f8c0e78b91f22e8caed0fbe48656dcf4767e4834f701b8f62',
  handshakeHash: '669c8640d9e42a3cda2f232f78597ceefb01daa6e3df81181ccce6fc6b5026bf',
  messages: [
    { payload: '4c756477696720766f6e204d69736573', ciphertext: 'ca35def5ae56cec33dc2036731ab14896bc4c75dbb07a61f879f8e3afa4c79444e417bc55c7a8166c993356c1be41ef67818a292426f301556c7f26b21d25ddb097153891a9a956cff47b83e63ad8d701c1342c209cff1ca5ecd43402762ac249e3bd3a4c0a145fe07cb5dae28ea13a3' },
    { payload: '4d757272617920526f746862617264', ciphertext: '95ebc60d2b1fa672c1f46a8aa265ef51bfe38e7ccb39ec5be34069f144808843af2ccf9972e22afc67aeafcd25162f7f98c363b7762e3e4cb7d272e39f27a5' },
    { payload: '462e20412e20486179656b', ciphertext: '66acfc92e3197de166809e6d4d5d003dcc819a84bc3522ca53c9d9' },
    { payload: '4361726c204d656e676572', ciphertext: '71f89aa6533a6de70b0826864dd75f60806ee40170c16290189eb3' },
    { payload: '4a65616e2d426170746973746520536179', ciphertext: '4795a3423550c8bf00386bd496a3e2c76c10669d2a75ab8f79b5094c5412a25705' },
    { payload: '457567656e2042f6686d20766f6e2042617765726b', ciphertext: 'aa0bb39097555c918e40be82abc2b909eb79d9eb87adb07e268fc37323a6cf904fd01fb391' },
  ],
};

const hex = (s: string): Uint8Array =>
  Uint8Array.from(s.match(/../g)!.map((b) => Number.parseInt(b, 16)));
const hubPublic = (priv: Uint8Array): Uint8Array => x25519.getPublicKey(priv);
const initiatorPublic = (): Uint8Array => x25519.getPublicKey(hex(V.initStatic));
const str = (b: Uint8Array): string => Array.from(b, (x) => x.toString(16).padStart(2, '0')).join('');

function initiatorFromVector(): NoiseSession {
  const s = NoiseSession.forTest({
    staticPriv: hex(V.initStatic),
    ephemeralPriv: hex(V.initEphemeral),
    prologue: hex(V.prologue),
  });
  return s;
}

describe('the Noise handshake', () => {
  it('the handshake reproduces the published IK vectors', () => {
    const s = initiatorFromVector();
    const msg1 = s.writeMessage1(hex(V.initRemoteStatic), hex(V.messages[0]!.payload));
    expect(str(msg1)).toBe(V.messages[0]!.ciphertext);

    const payload2 = s.readMessage2(hex(V.messages[1]!.ciphertext));
    expect(str(payload2)).toBe(V.messages[1]!.payload);
    expect(s.done).toBe(true);
    // The handshake hash is what both sides would have to agree on for any
    // later binding; a mismatch here means the transcripts differ.
    expect(str(s.handshakeHash)).toBe(V.handshakeHash);
  });

  it('what the app seals, the published vector opens', () => {
    const s = initiatorFromVector();
    s.writeMessage1(hex(V.initRemoteStatic), hex(V.messages[0]!.payload));
    s.readMessage2(hex(V.messages[1]!.ciphertext));

    // Messages alternate: the initiator sends 2 and 4, receives 3 and 5.
    expect(str(s.seal(hex(V.messages[2]!.payload)))).toBe(V.messages[2]!.ciphertext);
    expect(str(s.open(hex(V.messages[3]!.ciphertext)))).toBe(V.messages[3]!.payload);
    expect(str(s.seal(hex(V.messages[4]!.payload)))).toBe(V.messages[4]!.ciphertext);
    expect(str(s.open(hex(V.messages[5]!.ciphertext)))).toBe(V.messages[5]!.payload);
  });

  it('a second handshake on the same session is refused', () => {
    // Review Focus 5, the app's half. Starting a fresh handshake on a session
    // that already has keys would throw away the channel silently and the
    // caller would never learn which keys its next frame went out under.
    const s = initiatorFromVector();
    s.writeMessage1(hex(V.initRemoteStatic), hex(V.messages[0]!.payload));
    expect(() => s.writeMessage1(hex(V.initRemoteStatic))).toThrow();
    s.readMessage2(hex(V.messages[1]!.ciphertext));
    expect(() => s.writeMessage1(hex(V.initRemoteStatic))).toThrow();
    expect(() => s.readMessage2(hex(V.messages[1]!.ciphertext))).toThrow();
  });

  it('a frame that was tampered with does not open', () => {
    const s = initiatorFromVector();
    s.writeMessage1(hex(V.initRemoteStatic), hex(V.messages[0]!.payload));
    s.readMessage2(hex(V.messages[1]!.ciphertext));
    const bad = hex(V.messages[3]!.ciphertext);
    bad[2] = (bad[2]! ^ 0x01) & 0xff;
    expect(() => s.open(bad)).toThrow();
  });

  it('sealing or opening before the handshake is finished is refused', () => {
    const s = initiatorFromVector();
    expect(() => s.seal(new Uint8Array([1]))).toThrow();
    expect(() => s.open(new Uint8Array(32))).toThrow();
  });

  it('a hub key of the wrong length is refused before anything goes out', () => {
    // A truncated or empty key would otherwise produce a handshake the hub
    // cannot answer, and the app would blame the network.
    const s = initiatorFromVector();
    expect(() => s.writeMessage1(new Uint8Array(31))).toThrow();
  });
});

describe('both halves of the handshake', () => {
  it('the responder reproduces the published vectors too', () => {
    // The hub's side, against the same bytes. This is what lets the mock hub
    // stand in for the firmware in every other test: the two run the same
    // handshake, not two that merely resemble each other.
    const r = NoiseSession.forTest({
      staticPriv: hex('4a3acbfdb163dec651dfa3194dece676d437029c62a408b4c5ea9114246e4893'),
      ephemeralPriv: hex('bbdb4cdbd309f1a1f2e1456967fe288cadd6f712d65dc7b7793d5e63da6b375b'),
      prologue: hex(V.prologue),
      responder: true,
    });
    const { peerStatic, payload } = r.readMessage1(hex(V.messages[0]!.ciphertext));
    expect(str(payload)).toBe(V.messages[0]!.payload);
    // The initiator's static key, which a hub then looks up in its list — a
    // handshake that completes proves the caller holds a key, never that the
    // home accepts it.
    expect(str(peerStatic)).toBe(str(initiatorPublic()));

    expect(str(r.writeMessage2(hex(V.messages[1]!.payload)))).toBe(V.messages[1]!.ciphertext);
    expect(r.done).toBe(true);
    expect(str(r.handshakeHash)).toBe(V.handshakeHash);

    // And the directions are not crossed over: what the initiator sealed, the
    // responder opens.
    expect(str(r.open(hex(V.messages[2]!.ciphertext)))).toBe(V.messages[2]!.payload);
    expect(str(r.seal(hex(V.messages[3]!.payload)))).toBe(V.messages[3]!.ciphertext);
  });

  it('a phone and a hub with fresh keys reach the same channel', () => {
    const hubPriv = Uint8Array.from({ length: 32 }, (_, i) => (i * 7 + 3) & 0xff);
    const phonePriv = Uint8Array.from({ length: 32 }, (_, i) => (i * 11 + 5) & 0xff);
    const hub = NoiseSession.forResponder(hubPriv);
    const phone = NoiseSession.forDevice(phonePriv);

    const m1 = phone.writeMessage1(hubPublic(hubPriv));
    expect(m1).toHaveLength(96);
    const { peerStatic } = hub.readMessage1(m1);
    expect(str(peerStatic)).toBe(str(hubPublic(phonePriv)));
    const m2 = hub.writeMessage2();
    expect(m2).toHaveLength(48);
    phone.readMessage2(m2);

    const text = new TextEncoder().encode('{"type":"hello"}');
    expect(new TextDecoder().decode(hub.open(phone.seal(text)))).toBe('{"type":"hello"}');
    expect(new TextDecoder().decode(phone.open(hub.seal(text)))).toBe('{"type":"hello"}');
  });

  it('a phone with the wrong hub key gets no channel', () => {
    // The whole reason IK is the pattern: a phone that does not already know
    // this hub cannot be talked into a handshake with something pretending.
    const hubPriv = Uint8Array.from({ length: 32 }, (_, i) => (i * 7 + 3) & 0xff);
    const impostor = Uint8Array.from({ length: 32 }, (_, i) => (i * 13 + 1) & 0xff);
    const hub = NoiseSession.forResponder(hubPriv);
    const phone = NoiseSession.forDevice(Uint8Array.from({ length: 32 }, (_, i) => (i + 9) & 0xff));
    expect(() => hub.readMessage1(phone.writeMessage1(hubPublic(impostor)))).toThrow();
  });
});
