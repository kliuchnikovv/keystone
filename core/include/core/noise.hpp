// Noise_IK_25519_AESGCM_SHA256 — the handshake that makes a phone and this hub
// each certain who the other is, and gives them a channel nobody in between can
// read (design doc §5.4).
//
// IK: the Initiator already Knows the responder's static key. The phone learns
// the hub's channel key when it first meets the hub — over the setup access
// point, over Bluetooth, or from the hub's own reply — and from then on a
// handshake that completes IS proof it is talking to that hub and no other.
// There is no certificate and nothing to trust in the middle.
//
// The session holds about 250 bytes and allocates nothing: the caller owns
// every buffer, and a co-processor-sized budget stays a co-processor-sized
// budget no matter how many phones connect.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/crypto.hpp"

namespace core::noise {

// Handshake message sizes with an empty payload. A payload adds its own length
// (it is sealed, so the tag is already counted here).
inline constexpr std::size_t kMsg1Len = 96;   // e(32) + sealed s(48) + tag(16)
inline constexpr std::size_t kMsg2Len = 48;   // e(32) + tag(16)
inline constexpr std::size_t kOverhead = 16;  // a transport frame's tag

enum class Role : std::uint8_t { Initiator, Responder };

enum class Status : std::uint8_t {
  Ok,
  // The handshake is not finished, so there is no transport channel yet.
  NeedMore,
  // Malformed, truncated, tampered with, or replayed. The session is finished:
  // every later call returns this too. One status for all of them on purpose —
  // telling an attacker which of their guesses was closer is a favour.
  BadMessage,
  // Reserved for the owner of the key list (the hub): a Session has no list and
  // never decides who is allowed, it only says whose key knocked.
  Unauthorized,
  // 2^64 frames went out on this key. Reusing a nonce would hand the attacker
  // the keystream, so the session stops instead.
  NonceExhausted,
};

class Session {
 public:
  // `peer_static_or_zero` is the responder's public key for an initiator, and
  // is ignored for a responder (which learns the initiator's key from the
  // first message). Resets everything: a Session can be begun again.
  void begin(Role role, const crypto::X25519Key& own_priv,
             const crypto::X25519Key& own_pub,
             const crypto::X25519Key& peer_static_or_zero);

  // Writes the next handshake message. `payload` may be null when `len` is 0.
  Status write_message(const std::uint8_t* payload, std::size_t len,
                       std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);

  // Reads the next handshake message and gives back its payload.
  Status read_message(const std::uint8_t* in, std::size_t len,
                      std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);

  bool handshake_done() const { return done_; }

  // Whose static key knocked. Meaningful to a responder after it has read
  // message 1; that is when the hub looks the key up in its list.
  const crypto::X25519Key& peer_static() const { return rs_; }

  // The handshake hash, which both sides compute identically and which no third
  // party can predict. Later work binds channel-level claims to it.
  const std::uint8_t* handshake_hash() const { return h_; }

  Status seal(const std::uint8_t* plain, std::size_t len,
              std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);
  Status open(const std::uint8_t* sealed, std::size_t len,
              std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);

 protected:
  // Tests only. A published Noise vector fixes both the prologue and the
  // ephemeral keys, and bytes cannot be reproduced without them. Neither is
  // reachable from the public API: a real session's ephemeral key comes from
  // the random source and from nowhere else.
  void begin_with(Role role, const crypto::X25519Key& own_priv,
                  const crypto::X25519Key& own_pub,
                  const crypto::X25519Key& peer_static_or_zero,
                  const std::uint8_t* prologue, std::size_t prologue_len);
  void force_ephemeral(const crypto::X25519Key& priv, const crypto::X25519Key& pub);
  void force_send_nonce(std::uint64_t n) { send_n_ = n; }

 private:
  void mix_hash(const std::uint8_t* data, std::size_t len);
  bool mix_key(const crypto::X25519Key& input);
  bool encrypt_and_hash(const std::uint8_t* plain, std::size_t len,
                        std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);
  bool decrypt_and_hash(const std::uint8_t* sealed, std::size_t len,
                        std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);
  bool split();
  void fail();

  std::uint8_t h_[32]{};
  std::uint8_t ck_[32]{};
  std::uint8_t k_[32]{};
  bool has_k_ = false;
  std::uint64_t n_ = 0;  // the handshake cipher's counter

  crypto::X25519Key s_priv_{}, s_pub_{};
  crypto::X25519Key e_priv_{}, e_pub_{};
  crypto::X25519Key rs_{}, re_{};
  bool have_forced_e_ = false;

  Role role_ = Role::Initiator;
  std::uint8_t step_ = 0;
  bool done_ = false;
  bool broken_ = false;

  std::uint8_t send_k_[32]{}, recv_k_[32]{};
  std::uint64_t send_n_ = 0, recv_n_ = 0;
};

}  // namespace core::noise
