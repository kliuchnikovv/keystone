// Known-answer tests for the crypto seam.
//
// Deliberately no round-trip checks ("what I sealed, I can open"): an
// implementation can be wrong in both directions at once and still round-trip.
// Every case here compares against bytes published by someone else.
#include <doctest/doctest.h>

#include <cstring>
#include <string>

#include "core/crypto.hpp"

using namespace core::crypto;

namespace {

std::string to_hex(const std::uint8_t* b, std::size_t n) {
  static const char* kDigits = "0123456789abcdef";
  std::string s;
  s.reserve(n * 2);
  for (std::size_t i = 0; i < n; ++i) {
    s.push_back(kDigits[b[i] >> 4]);
    s.push_back(kDigits[b[i] & 0x0f]);
  }
  return s;
}

void from_hex(const char* hex, std::uint8_t* out, std::size_t n) {
  for (std::size_t i = 0; i < n; ++i) {
    auto nib = [](char c) -> std::uint8_t {
      if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
      return static_cast<std::uint8_t>((c | 0x20) - 'a' + 10);
    };
    out[i] = static_cast<std::uint8_t>((nib(hex[i * 2]) << 4) | nib(hex[i * 2 + 1]));
  }
}

}  // namespace

// RFC 7748, section 6.1 — the Diffie-Hellman example.
TEST_CASE("x25519 matches RFC 7748 section 6.1") {
  X25519Key alice_priv{}, bob_priv{}, alice_pub{}, bob_pub{}, shared{};
  from_hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", alice_priv.b, 32);
  from_hex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb", bob_priv.b, 32);
  from_hex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a", alice_pub.b, 32);
  from_hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", bob_pub.b, 32);

  REQUIRE(x25519_dh(alice_priv, bob_pub, shared));
  CHECK(to_hex(shared.b, 32) == "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");

  // The other side derives the same secret from its own private key.
  X25519Key other{};
  REQUIRE(x25519_dh(bob_priv, alice_pub, other));
  CHECK(to_hex(other.b, 32) == "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
}

TEST_CASE("a generated keypair agrees with the other side") {
  X25519Key a_priv{}, a_pub{}, b_priv{}, b_pub{}, s1{}, s2{};
  REQUIRE(x25519_keypair(a_priv, a_pub));
  REQUIRE(x25519_keypair(b_priv, b_pub));
  CHECK(to_hex(a_pub.b, 32) != to_hex(b_pub.b, 32));

  REQUIRE(x25519_dh(a_priv, b_pub, s1));
  REQUIRE(x25519_dh(b_priv, a_pub, s2));
  CHECK(to_hex(s1.b, 32) == to_hex(s2.b, 32));
}

// GCM test case 14 from McGrew & Viega's "The Galois/Counter Mode of Operation"
// (the set NIST publishes with SP 800-38D): AES-256, all-zero key, all-zero IV,
// 16 zero bytes of plaintext, no additional data. An all-zero IV is what our
// counter nonce 0 produces, so this published case is reachable through the API.
TEST_CASE("aes-256-gcm matches the published GCM test case 14") {
  std::uint8_t key[32] = {};
  std::uint8_t plain[16] = {};
  std::uint8_t out[64] = {};
  std::size_t out_len = 0;

  REQUIRE(aead_seal(key, 0, nullptr, 0, plain, sizeof(plain), out, sizeof(out), out_len));
  CHECK(out_len == 32);  // 16 bytes of ciphertext, 16 of tag
  CHECK(to_hex(out, out_len) ==
        "cea7403d4d606b6e074ec5d3baf39d18"    // ciphertext
        "d0d1c8a799996bf0265b98b5d48ab919");  // tag
}

// The published cases carry no additional data, and Noise authenticates its
// handshake hash as additional data on every frame — so this case pins that
// path. Its expected bytes come from an independent implementation (Python
// `cryptography`, i.e. OpenSSL), not from this code.
TEST_CASE("aes-256-gcm authenticates the additional data") {
  std::uint8_t key[32] = {};
  from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", key, 32);
  const auto* ad = reinterpret_cast<const std::uint8_t*>("HandshakeHash");
  const auto* pt = reinterpret_cast<const std::uint8_t*>("keystone");
  std::uint8_t out[64] = {};
  std::size_t out_len = 0;

  REQUIRE(aead_seal(key, 1, ad, 13, pt, 8, out, sizeof(out), out_len));
  CHECK(out_len == 24);
  CHECK(to_hex(out, out_len) == "7eb3c68f309b5e7b7df0db153494cf227ece7753fdddc00a");

  // It opens with that additional data, and not with any other.
  std::uint8_t back[64] = {};
  std::size_t back_len = 0;
  REQUIRE(aead_open(key, 1, ad, 13, out, out_len, back, sizeof(back), back_len));
  CHECK(back_len == 8);
  CHECK(std::memcmp(back, pt, 8) == 0);
  CHECK_FALSE(aead_open(key, 1, ad, 12, out, out_len, back, sizeof(back), back_len));
  CHECK_FALSE(aead_open(key, 2, ad, 13, out, out_len, back, sizeof(back), back_len));
}

// RFC 5869, appendix A.3 (test case 3): empty salt, empty info, L = 42.
// Empty info is exactly the shape Noise's HKDF has, and its 42 output bytes are
// our first output followed by the first 10 bytes of our second, so one
// published vector checks both.
TEST_CASE("hkdf-sha256 matches RFC 5869 test case 3") {
  std::uint8_t ikm[22];
  std::memset(ikm, 0x0b, sizeof(ikm));
  std::uint8_t out1[32] = {}, out2[32] = {};

  // It reports success. A derivation that cannot report failure is a
  // derivation whose caller keys a session with zeros and never learns.
  REQUIRE(hkdf_sha256(nullptr, 0, ikm, sizeof(ikm), out1, out2));

  const std::string okm = to_hex(out1, 32) + to_hex(out2, 10);
  CHECK(okm ==
        "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d"
        "9d201395faa4b61a96c8");
}

TEST_CASE("random_bytes fills the buffer and differs between calls") {
  std::uint8_t a[32] = {}, b[32] = {};
  REQUIRE(random_bytes(a, sizeof(a)));
  REQUIRE(random_bytes(b, sizeof(b)));
  CHECK(to_hex(a, 32) != to_hex(b, 32));

  // A zero-length ask is not an error, and it writes nothing.
  CHECK(random_bytes(a, 0));
}

TEST_CASE("sealing refuses a buffer that is too small") {
  std::uint8_t key[32] = {};
  std::uint8_t plain[16] = {};
  std::uint8_t out[31] = {};  // one short of ciphertext + tag
  std::size_t out_len = 123;

  CHECK_FALSE(aead_seal(key, 0, nullptr, 0, plain, sizeof(plain), out, sizeof(out), out_len));
  CHECK(out_len == 0);
}
