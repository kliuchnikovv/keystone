// Noise_IK_25519_AESGCM_SHA256, the app's half.
//
// The same protocol the hub speaks (core/src/noise.cpp), written from the
// Noise Protocol Framework specification (revision 34). What says it is right
// is the published vectors in app/test/noise.test.ts — the very bytes the
// firmware checks itself against — so the two halves cannot drift apart, and
// both are interoperable rather than merely self-consistent.
//
// IK: the phone is the initiator and must know the hub's static key before it
// can send a byte. A phone with the wrong key for this hub gets a handshake
// that simply does not complete; it cannot be talked into a weaker one.
import { gcm } from '@noble/ciphers/aes.js';
import { x25519 } from '@noble/curves/ed25519.js';
import { hmac } from '@noble/hashes/hmac.js';
import { sha256 } from '@noble/hashes/sha2.js';

const PROTOCOL = 'Noise_IK_25519_AESGCM_SHA256';
export const MSG1_LENGTH = 96;
export const MSG2_LENGTH = 48;
export const OVERHEAD = 16;

function concat(...parts: Uint8Array[]): Uint8Array {
  let n = 0;
  for (const p of parts) n += p.length;
  const out = new Uint8Array(n);
  let at = 0;
  for (const p of parts) {
    out.set(p, at);
    at += p.length;
  }
  return out;
}

/** Noise's HKDF: extract with the chaining key as salt, then two outputs. */
function hkdf2(ck: Uint8Array, input: Uint8Array): [Uint8Array, Uint8Array] {
  const prk = hmac(sha256, ck, input);
  const o1 = hmac(sha256, prk, Uint8Array.of(1));
  const o2 = hmac(sha256, prk, concat(o1, Uint8Array.of(2)));
  return [o1, o2];
}

/**
 * The AEAD nonce. Noise §12.3: for AESGCM the 96-bit nonce is 32 zero bits
 * followed by the counter BIG-endian. (ChaChaPoly is the little-endian one —
 * getting this backwards is invisible at counter 0, so the first frame in each
 * direction works and the second does not.)
 */
function nonce(n: bigint): Uint8Array {
  const out = new Uint8Array(12);
  let v = n;
  for (let i = 11; i >= 4; i--) {
    out[i] = Number(v & 0xffn);
    v >>= 8n;
  }
  return out;
}

export interface TestOverrides {
  staticPriv: Uint8Array;
  ephemeralPriv?: Uint8Array;
  prologue?: Uint8Array;
  responder?: boolean;
}

export type Role = 'initiator' | 'responder';

export class NoiseSession {
  private h: Uint8Array;
  private ck: Uint8Array;
  private k: Uint8Array | null = null;
  private n = 0n;

  private readonly sPriv: Uint8Array;
  private readonly sPub: Uint8Array;
  private readonly forcedEphemeral: Uint8Array | undefined;

  private sendK: Uint8Array | null = null;
  private recvK: Uint8Array | null = null;
  private sendN = 0n;
  private recvN = 0n;

  private step: 'msg1' | 'msg2' | 'transport' | 'broken' = 'msg1';
  private readonly role: Role;

  private constructor(
    staticPriv: Uint8Array,
    ephemeralPriv?: Uint8Array,
    prologue?: Uint8Array,
    role: Role = 'initiator',
  ) {
    if (staticPriv.length !== 32) throw new Error('the device key must be 32 bytes');
    this.role = role;
    this.sPriv = staticPriv;
    this.sPub = x25519.getPublicKey(staticPriv);

    // Noise: a protocol name of at most HASHLEN bytes is the name padded with
    // zeros. Ours is 28 bytes, so it is padded, not hashed.
    const h = new Uint8Array(32);
    for (let i = 0; i < PROTOCOL.length; i++) h[i] = PROTOCOL.charCodeAt(i);
    this.h = h;
    this.ck = h.slice();
    this.forcedEphemeral = ephemeralPriv;
    this.mixHash(prologue ?? new Uint8Array(0));
    // IK's pre-message: the responder's static key is mixed in before a byte
    // goes out. The responder knows it is its own; the initiator is told it,
    // and mixes it in writeMessage1 once it has it.
    if (role === 'responder') this.mixHash(this.sPub);
  }

  /** A session for this device's key. */
  static forDevice(staticPriv: Uint8Array): NoiseSession {
    return new NoiseSession(staticPriv);
  }

  /**
   * The hub's side. Only the mock hub uses this in the app — the real hub is
   * the firmware — but it is the same code path, so a test against the mock
   * exercises the handshake the app will really perform.
   */
  static forResponder(staticPriv: Uint8Array): NoiseSession {
    return new NoiseSession(staticPriv, undefined, undefined, 'responder');
  }

  /** Only for the published vectors: a fixed ephemeral and prologue. */
  static forTest(o: TestOverrides): NoiseSession {
    return new NoiseSession(
      o.staticPriv,
      o.ephemeralPriv,
      o.prologue,
      o.responder === true ? 'responder' : 'initiator',
    );
  }

  get done(): boolean {
    return this.step === 'transport';
  }

  get handshakeHash(): Uint8Array {
    return this.h.slice();
  }

  private mixHash(data: Uint8Array): void {
    this.h = data.length > 0 ? sha256(concat(this.h, data)) : sha256(this.h);
  }

  private mixKey(input: Uint8Array): void {
    const [ck, k] = hkdf2(this.ck, input);
    this.ck = ck;
    this.k = k;
    this.n = 0n;
  }

  // Before any key exists these are plain copies that still go through the
  // hash — that is what the specification says, and it is why message 1's
  // ephemeral key travels in the clear.
  private encryptAndHash(plain: Uint8Array): Uint8Array {
    const out =
      this.k === null ? plain.slice() : gcm(this.k, nonce(this.n++), this.h).encrypt(plain);
    this.mixHash(out);
    return out;
  }

  private decryptAndHash(sealed: Uint8Array): Uint8Array {
    const out =
      this.k === null ? sealed.slice() : gcm(this.k, nonce(this.n++), this.h).decrypt(sealed);
    // The hash takes the bytes that were on the wire, not the plaintext.
    this.mixHash(sealed);
    return out;
  }

  private split(): void {
    const [k1, k2] = hkdf2(this.ck, new Uint8Array(0));
    // The initiator sends on the first key and receives on the second; the
    // responder does the reverse. Each direction has its own counter, so one
    // side's traffic can never consume the other's nonces.
    this.sendK = this.role === 'initiator' ? k1 : k2;
    this.recvK = this.role === 'initiator' ? k2 : k1;
    this.sendN = 0n;
    this.recvN = 0n;
    this.k = null;
    this.step = 'transport';
  }

  private fail(why: string): never {
    this.step = 'broken';
    this.k = null;
    this.sendK = null;
    this.recvK = null;
    throw new Error(why);
  }

  /**
   * Message 1: `e, es, s, ss`. The hub's static key has to be the real one —
   * a wrong or truncated key gives a handshake the hub cannot answer, and the
   * app would then blame the network, so the length is checked here.
   */
  writeMessage1(hubStatic: Uint8Array, payload: Uint8Array = new Uint8Array(0)): Uint8Array {
    if (this.role !== 'initiator') throw new Error('only the initiator writes message 1');
    if (this.step !== 'msg1') {
      // Not a silent restart: the caller would never learn which keys its next
      // frame went out under.
      throw new Error('this session has already started its handshake');
    }
    if (hubStatic.length !== 32) throw new Error("the hub's channel key must be 32 bytes");

    const ePriv = this.forcedEphemeral ?? randomSecret();
    this.ephemeralPriv = ePriv;
    const ePub = x25519.getPublicKey(ePriv);
    this.rs = hubStatic.slice();

    // IK's pre-message: both sides mix the responder's static key in before a
    // byte goes out.
    this.mixHash(this.rs);
    this.mixHash(ePub);
    this.mixKey(x25519.getSharedSecret(ePriv, this.rs));
    const sealedStatic = this.encryptAndHash(this.sPub);
    this.mixKey(x25519.getSharedSecret(this.sPriv, this.rs));
    const sealedPayload = this.encryptAndHash(payload);

    this.step = 'msg2';
    return concat(ePub, sealedStatic, sealedPayload);
  }

  /** Message 2: `e, ee, se`. Returns the payload the hub sent with it. */
  readMessage2(msg: Uint8Array): Uint8Array {
    if (this.role !== 'initiator') throw new Error('only the initiator reads message 2');
    if (this.step !== 'msg2') throw new Error('this session is not waiting for message 2');
    if (msg.length < 32 + OVERHEAD) this.fail('message 2 is too short');

    const re = msg.slice(0, 32);
    this.mixHash(re);
    try {
      this.mixKey(x25519.getSharedSecret(this.ephemeralPriv!, re));
      this.mixKey(x25519.getSharedSecret(this.sPriv, re));
      const payload = this.decryptAndHash(msg.slice(32));
      this.split();
      return payload;
    } catch {
      // Wrong hub, wrong key, or a tampered frame — indistinguishable on
      // purpose, and all of them end the session.
      return this.fail('the hub did not answer the handshake');
    }
  }

  /**
   * The responder's message 1: `e, es, s, ss`. Returns the initiator's static
   * key — which the caller must then look up in its list of allowed devices,
   * because a handshake that completes only proves the caller holds *a* key,
   * never that it holds one this home accepts.
   */
  readMessage1(msg: Uint8Array): { peerStatic: Uint8Array; payload: Uint8Array } {
    if (this.role !== 'responder') throw new Error('only the responder reads message 1');
    if (this.step !== 'msg1') throw new Error('this session has already started its handshake');
    if (msg.length < 32 + 32 + OVERHEAD + OVERHEAD) this.fail('message 1 is too short');

    const re = msg.slice(0, 32);
    this.mixHash(re);
    try {
      this.mixKey(x25519.getSharedSecret(this.sPriv, re));
      const rs = this.decryptAndHash(msg.slice(32, 32 + 32 + OVERHEAD));
      if (rs.length !== 32) this.fail('the static key in message 1 is the wrong size');
      this.mixKey(x25519.getSharedSecret(this.sPriv, rs));
      const payload = this.decryptAndHash(msg.slice(32 + 32 + OVERHEAD));
      this.remoteEphemeral = re;
      this.rs = rs as Uint8Array;
      this.step = 'msg2';
      return { peerStatic: rs, payload };
    } catch {
      return this.fail('message 1 did not open');
    }
  }

  /** The responder's message 2: `e, ee, se`. */
  writeMessage2(payload: Uint8Array = new Uint8Array(0)): Uint8Array {
    if (this.role !== 'responder') throw new Error('only the responder writes message 2');
    if (this.step !== 'msg2') throw new Error('this session is not waiting to write message 2');

    const ePriv = this.forcedEphemeral ?? randomSecret();
    const ePub = x25519.getPublicKey(ePriv);
    this.mixHash(ePub);
    this.mixKey(x25519.getSharedSecret(ePriv, this.remoteEphemeral!));
    this.mixKey(x25519.getSharedSecret(ePriv, this.rs));
    const sealed = this.encryptAndHash(payload);
    this.split();
    return concat(ePub, sealed);
  }

  seal(plain: Uint8Array): Uint8Array {
    if (this.step !== 'transport' || this.sendK === null) {
      throw new Error('the channel is not up yet');
    }
    return gcm(this.sendK, nonce(this.sendN++)).encrypt(plain);
  }

  open(sealed: Uint8Array): Uint8Array {
    if (this.step !== 'transport' || this.recvK === null) {
      throw new Error('the channel is not up yet');
    }
    const out = gcm(this.recvK, nonce(this.recvN)).decrypt(sealed);
    // Only a frame that opened moves the counter: a replayed or corrupted one
    // must not consume a nonce, or the next real frame would be unreadable.
    this.recvN++;
    return out;
  }

  // Kept across the two handshake messages.
  private rs: Uint8Array = new Uint8Array(32);
  private ephemeralPriv: Uint8Array | undefined;
  private remoteEphemeral: Uint8Array | undefined;
}

function randomSecret(): Uint8Array {
  const u = x25519.utils as {
    randomSecretKey?: () => Uint8Array;
    randomPrivateKey?: () => Uint8Array;
  };
  return (u.randomSecretKey ?? u.randomPrivateKey)!();
}
