// The crypto seam: the only place the rest of keystone asks for a curve, a
// cipher or a key derivation.
//
// There is ONE implementation behind it (core/src/crypto_mbedtls.cpp, on
// mbedTLS), and the host tests run that same implementation — the host build
// fetches mbedTLS for exactly this reason. A separate "test backend" would let
// the host tests pass while the code on the chip was wrong, which is the one
// failure a crypto seam must not have.
//
// Every function returns false rather than throwing, and leaves its output
// untouched on failure: a caller that forgets to check gets no plaintext.
#pragma once

#include <cstddef>
#include <cstdint>

namespace core::crypto {

// A Curve25519 scalar or point. Private keys are stored unclamped; clamping is
// part of the operation, as RFC 7748 specifies.
struct X25519Key {
  std::uint8_t b[32];
};

constexpr std::size_t kKeySize = 32;
constexpr std::size_t kTagSize = 16;  // AES-GCM tag, appended to the ciphertext

// A fresh keypair from the system's random source.
bool x25519_keypair(X25519Key& priv, X25519Key& pub);

// The X25519 function: out = scalar(priv) * point(peer_pub).
bool x25519_dh(const X25519Key& priv, const X25519Key& peer_pub, X25519Key& out);

// AES-256-GCM. The nonce is Noise's (section 12.3): four zero bytes, then the
// counter big-endian, twelve bytes in all. `out` receives ciphertext followed by the
// 16-byte tag, so it needs plain_len + 16 bytes.
bool aead_seal(const std::uint8_t key[32], std::uint64_t nonce,
               const std::uint8_t* ad, std::size_t ad_len,
               const std::uint8_t* plain, std::size_t plain_len,
               std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);

// The inverse. `sealed` is ciphertext followed by its tag. Returns false — and
// writes nothing — if the tag does not verify.
bool aead_open(const std::uint8_t key[32], std::uint64_t nonce,
               const std::uint8_t* ad, std::size_t ad_len,
               const std::uint8_t* sealed, std::size_t sealed_len,
               std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);

// Noise's HKDF: extract with `salt` as the key, then expand with an empty info
// into two 32-byte outputs. `salt` may be null when `salt_len` is 0.
//
// False means no key was derived. The outputs are zeroed in that case, which is
// precisely why the result must be checked: a caller that ignores it would key
// a session with zeros and never find out.
[[nodiscard]] bool hkdf_sha256(const std::uint8_t* salt, std::size_t salt_len,
                 const std::uint8_t* ikm, std::size_t ikm_len,
                 std::uint8_t out1[32], std::uint8_t out2[32]);

// Bytes from the system's random source. False means no randomness was
// available — a caller must treat that as fatal, never as "use what is there".
bool random_bytes(std::uint8_t* out, std::size_t len);

}  // namespace core::crypto
