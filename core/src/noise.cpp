// Noise_IK_25519_AESGCM_SHA256, written from the Noise Protocol Framework
// specification (revision 34). The published vectors in core/test are what say
// it is right: they were produced by somebody else's implementation, so
// matching them byte for byte is interoperability and not self-agreement.
#include "core/noise.hpp"

#include <cstring>

#include "core/sha256.hpp"

namespace core::noise {
namespace {

// Noise: if the protocol name is at most HASHLEN bytes, h is the name padded
// with zeros; otherwise h is its hash. Ours is 28 bytes, so it is padded.
constexpr char kProtocolName[] = "Noise_IK_25519_AESGCM_SHA256";
static_assert(sizeof(kProtocolName) - 1 <= 32, "the name must fit in the hash");

}  // namespace

void Session::mix_hash(const std::uint8_t* data, std::size_t len) {
  Sha256 sha;
  sha.update(h_, sizeof(h_));
  if (len > 0) sha.update(data, len);
  sha.finish(h_);
}

bool Session::mix_key(const crypto::X25519Key& input) {
  std::uint8_t new_ck[32], temp_k[32];
  if (!crypto::hkdf_sha256(ck_, sizeof(ck_), input.b, sizeof(input.b), new_ck, temp_k)) {
    return false;
  }
  std::memcpy(ck_, new_ck, sizeof(ck_));
  std::memcpy(k_, temp_k, sizeof(k_));
  has_k_ = true;
  n_ = 0;
  return true;
}

// During a handshake, before any key exists, these two are plain copies that
// still go through the hash — that is what the specification says, and it is
// why message 1's ephemeral key travels in the clear.
bool Session::encrypt_and_hash(const std::uint8_t* plain, std::size_t len,
                               std::uint8_t* out, std::size_t out_cap,
                               std::size_t& out_len) {
  if (!has_k_) {
    if (out_cap < len) return false;
    if (len > 0) std::memcpy(out, plain, len);
    out_len = len;
  } else {
    if (!crypto::aead_seal(k_, n_, h_, sizeof(h_), plain, len, out, out_cap, out_len)) {
      return false;
    }
    ++n_;
  }
  mix_hash(out, out_len);
  return true;
}

bool Session::decrypt_and_hash(const std::uint8_t* sealed, std::size_t len,
                               std::uint8_t* out, std::size_t out_cap,
                               std::size_t& out_len) {
  if (!has_k_) {
    if (out_cap < len) return false;
    if (len > 0) std::memcpy(out, sealed, len);
    out_len = len;
  } else {
    if (!crypto::aead_open(k_, n_, h_, sizeof(h_), sealed, len, out, out_cap, out_len)) {
      return false;
    }
    ++n_;
  }
  // The hash takes the bytes that were on the wire, not the plaintext.
  mix_hash(sealed, len);
  return true;
}

bool Session::split() {
  std::uint8_t k1[32], k2[32];
  if (!crypto::hkdf_sha256(ck_, sizeof(ck_), nullptr, 0, k1, k2)) return false;
  // The initiator sends on the first key and receives on the second; the
  // responder does the reverse. Each direction gets its own counter, so one
  // side's traffic can never consume the other's nonces.
  if (role_ == Role::Initiator) {
    std::memcpy(send_k_, k1, 32);
    std::memcpy(recv_k_, k2, 32);
  } else {
    std::memcpy(send_k_, k2, 32);
    std::memcpy(recv_k_, k1, 32);
  }
  send_n_ = 0;
  recv_n_ = 0;
  done_ = true;
  return true;
}

void Session::fail() {
  broken_ = true;
  done_ = false;
  has_k_ = false;
  std::memset(k_, 0, sizeof(k_));
  std::memset(send_k_, 0, sizeof(send_k_));
  std::memset(recv_k_, 0, sizeof(recv_k_));
}

void Session::begin(Role role, const crypto::X25519Key& own_priv,
                    const crypto::X25519Key& own_pub,
                    const crypto::X25519Key& peer_static_or_zero) {
  begin_with(role, own_priv, own_pub, peer_static_or_zero, nullptr, 0);
}

void Session::begin_with(Role role, const crypto::X25519Key& own_priv,
                         const crypto::X25519Key& own_pub,
                         const crypto::X25519Key& peer_static_or_zero,
                         const std::uint8_t* prologue, std::size_t prologue_len) {
  *this = Session{};
  role_ = role;
  s_priv_ = own_priv;
  s_pub_ = own_pub;

  std::memset(h_, 0, sizeof(h_));
  std::memcpy(h_, kProtocolName, sizeof(kProtocolName) - 1);
  std::memcpy(ck_, h_, sizeof(ck_));
  mix_hash(prologue, prologue_len);

  // IK's pre-message: the responder's static key is known to both sides before
  // a byte goes out, and both mix it in. An initiator that has the wrong key
  // for this hub gets a handshake that simply does not complete.
  if (role == Role::Initiator) {
    rs_ = peer_static_or_zero;
    mix_hash(rs_.b, sizeof(rs_.b));
  } else {
    mix_hash(s_pub_.b, sizeof(s_pub_.b));
  }
}

void Session::force_ephemeral(const crypto::X25519Key& priv, const crypto::X25519Key& pub) {
  e_priv_ = priv;
  e_pub_ = pub;
  have_forced_e_ = true;
}

Status Session::write_message(const std::uint8_t* payload, std::size_t len,
                              std::uint8_t* out, std::size_t out_cap,
                              std::size_t& out_len) {
  out_len = 0;
  if (broken_ || done_) return Status::BadMessage;

  const bool is_msg1 = (role_ == Role::Initiator && step_ == 0);
  const bool is_msg2 = (role_ == Role::Responder && step_ == 1);
  if (!is_msg1 && !is_msg2) return Status::BadMessage;

  if (!have_forced_e_ && !crypto::x25519_keypair(e_priv_, e_pub_)) {
    fail();
    return Status::BadMessage;
  }

  std::size_t at = 0;
  if (out_cap < 32) {
    fail();
    return Status::BadMessage;
  }
  std::memcpy(out, e_pub_.b, 32);
  mix_hash(e_pub_.b, 32);
  at = 32;

  crypto::X25519Key dh{};
  std::size_t wrote = 0;

  if (is_msg1) {
    // e, es, s, ss
    if (!crypto::x25519_dh(e_priv_, rs_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
    if (!encrypt_and_hash(s_pub_.b, 32, out + at, out_cap - at, wrote)) {
      fail();
      return Status::BadMessage;
    }
    at += wrote;
    if (!crypto::x25519_dh(s_priv_, rs_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
  } else {
    // e, ee, se — for a responder, "se" is its own ephemeral against the
    // initiator's static.
    if (!crypto::x25519_dh(e_priv_, re_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
    if (!crypto::x25519_dh(e_priv_, rs_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
  }

  if (!encrypt_and_hash(payload, len, out + at, out_cap - at, wrote)) {
    fail();
    return Status::BadMessage;
  }
  at += wrote;
  out_len = at;

  ++step_;
  if (is_msg2 && !split()) {
    fail();
    return Status::BadMessage;
  }
  return Status::Ok;
}

Status Session::read_message(const std::uint8_t* in, std::size_t len,
                             std::uint8_t* out, std::size_t out_cap,
                             std::size_t& out_len) {
  out_len = 0;
  if (broken_ || done_) return Status::BadMessage;

  const bool is_msg1 = (role_ == Role::Responder && step_ == 0);
  const bool is_msg2 = (role_ == Role::Initiator && step_ == 1);
  if (!is_msg1 && !is_msg2) return Status::BadMessage;

  // Every handshake message starts with an ephemeral key. A frame too short to
  // hold one is rejected before any arithmetic touches it.
  const std::size_t floor = is_msg1 ? kMsg1Len : kMsg2Len;
  if (len < floor) {
    fail();
    return Status::BadMessage;
  }

  std::memcpy(re_.b, in, 32);
  mix_hash(re_.b, 32);
  std::size_t at = 32;

  crypto::X25519Key dh{};
  std::size_t got = 0;

  if (is_msg1) {
    // e, es, s, ss — "es" here is our own static against their ephemeral.
    if (!crypto::x25519_dh(s_priv_, re_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
    // The initiator's static key, sealed. Opening it is what proves the key is
    // not merely claimed: only its owner could have produced this.
    //
    // The length is checked again right here, against this read. The floor
    // above already guarantees it, but the guarantee is a constant computed
    // somewhere else, and this is the line that would read past the end of the
    // frame if the two ever drifted apart. The read happens inside mbedTLS, so
    // no sanitizer we run would catch it.
    constexpr std::size_t kSealedStatic = 32 + kOverhead;
    std::uint8_t rs_plain[32];
    if (len < at + kSealedStatic) {
      fail();
      return Status::BadMessage;
    }
    if (!decrypt_and_hash(in + at, kSealedStatic, rs_plain, sizeof(rs_plain), got) ||
        got != 32) {
      fail();
      return Status::BadMessage;
    }
    std::memcpy(rs_.b, rs_plain, 32);
    at += kSealedStatic;
    if (!crypto::x25519_dh(s_priv_, rs_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
  } else {
    // e, ee, se
    if (!crypto::x25519_dh(e_priv_, re_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
    if (!crypto::x25519_dh(s_priv_, re_, dh) || !mix_key(dh)) {
      fail();
      return Status::BadMessage;
    }
  }

  if (!decrypt_and_hash(in + at, len - at, out, out_cap, out_len)) {
    out_len = 0;
    fail();
    return Status::BadMessage;
  }

  ++step_;
  if (is_msg2 && !split()) {
    fail();
    return Status::BadMessage;
  }
  return Status::Ok;
}

Status Session::seal(const std::uint8_t* plain, std::size_t len,
                     std::uint8_t* out, std::size_t out_cap, std::size_t& out_len) {
  out_len = 0;
  if (broken_) return Status::BadMessage;
  if (!done_) return Status::NeedMore;
  // The last nonce is never spent: wrapping would repeat one, and a repeated
  // nonce under the same key gives away the keystream for both frames.
  if (send_n_ == UINT64_MAX) return Status::NonceExhausted;

  if (!crypto::aead_seal(send_k_, send_n_, nullptr, 0, plain, len, out, out_cap, out_len)) {
    return Status::BadMessage;
  }
  ++send_n_;
  return Status::Ok;
}

Status Session::open(const std::uint8_t* sealed, std::size_t len,
                     std::uint8_t* out, std::size_t out_cap, std::size_t& out_len) {
  out_len = 0;
  if (broken_) return Status::BadMessage;
  if (!done_) return Status::NeedMore;
  if (recv_n_ == UINT64_MAX) return Status::NonceExhausted;

  if (!crypto::aead_open(recv_k_, recv_n_, nullptr, 0, sealed, len, out, out_cap, out_len)) {
    out_len = 0;
    // A frame that does not verify is the end of this channel. Carrying on
    // would let someone feed the hub frames until one happened to land.
    fail();
    return Status::BadMessage;
  }
  ++recv_n_;
  return Status::Ok;
}

}  // namespace core::noise
