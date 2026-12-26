#include <doctest/doctest.h>

#include <cstring>
#include <string>
#include <vector>

#include "core/device_keys.hpp"
#include "core/noise.hpp"
#include "noise_vectors.hpp"

using namespace core;
using namespace core::noise;

namespace {

std::vector<std::uint8_t> unhex(const char* hex) {
  std::vector<std::uint8_t> out;
  for (std::size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
    auto nib = [](char c) -> std::uint8_t {
      if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
      return static_cast<std::uint8_t>((c | 0x20) - 'a' + 10);
    };
    out.push_back(static_cast<std::uint8_t>((nib(hex[i]) << 4) | nib(hex[i + 1])));
  }
  return out;
}

std::string to_hex(const std::uint8_t* b, std::size_t n) {
  static const char* kDigits = "0123456789abcdef";
  std::string s;
  for (std::size_t i = 0; i < n; ++i) {
    s.push_back(kDigits[b[i] >> 4]);
    s.push_back(kDigits[b[i] & 0x0f]);
  }
  return s;
}

crypto::X25519Key key_from(const char* hex) {
  crypto::X25519Key k{};
  const auto bytes = unhex(hex);
  std::memcpy(k.b, bytes.data(), 32);
  return k;
}

crypto::X25519Key public_of(const crypto::X25519Key& priv) {
  crypto::X25519Key base{}, pub{};
  base.b[0] = 9;
  REQUIRE(crypto::x25519_dh(priv, base, pub));
  return pub;
}

// Reaches the test-only hooks: a published vector fixes the prologue and both
// ephemeral keys, and the bytes cannot be reproduced without them.
class TestSession : public Session {
 public:
  using Session::begin_with;
  using Session::force_ephemeral;
  using Session::force_send_nonce;
};

}  // namespace

TEST_CASE("handshake reproduces the published IK vectors") {
  namespace v = noise_vectors;
  const auto prologue = unhex(v::kPrologue);

  const auto init_s = key_from(v::kInitStatic);
  const auto resp_s = key_from(v::kRespStatic);
  const auto init_e = key_from(v::kInitEphemeral);
  const auto resp_e = key_from(v::kRespEphemeral);
  const auto resp_s_pub = public_of(resp_s);

  // The vector states the responder's public key the initiator starts with; if
  // our curve disagreed with theirs, everything after would be meaningless.
  CHECK(to_hex(resp_s_pub.b, 32) == std::string(v::kInitRemoteStatic));

  TestSession init, resp;
  init.begin_with(Role::Initiator, init_s, public_of(init_s), resp_s_pub,
                  prologue.data(), prologue.size());
  resp.begin_with(Role::Responder, resp_s, resp_s_pub, crypto::X25519Key{},
                  prologue.data(), prologue.size());
  init.force_ephemeral(init_e, public_of(init_e));
  resp.force_ephemeral(resp_e, public_of(resp_e));

  std::uint8_t buf[512], back[512];
  std::size_t n = 0, m = 0;

  for (int i = 0; i < v::kMessageCount; ++i) {
    const auto payload = unhex(v::kMessages[i].payload);
    const auto want = unhex(v::kMessages[i].ciphertext);
    // Messages alternate, the initiator first.
    TestSession& from = (i % 2 == 0) ? init : resp;
    TestSession& to = (i % 2 == 0) ? resp : init;

    Status st = from.handshake_done()
                    ? from.seal(payload.data(), payload.size(), buf, sizeof(buf), n)
                    : from.write_message(payload.data(), payload.size(), buf, sizeof(buf), n);
    REQUIRE(st == Status::Ok);
    INFO("message ", i);
    CHECK(to_hex(buf, n) == to_hex(want.data(), want.size()));

    st = to.handshake_done() ? to.open(buf, n, back, sizeof(back), m)
                             : to.read_message(buf, n, back, sizeof(back), m);
    REQUIRE(st == Status::Ok);
    CHECK(to_hex(back, m) == to_hex(payload.data(), payload.size()));
  }

  CHECK(to_hex(init.handshake_hash(), 32) == std::string(v::kHandshakeHash));
  CHECK(to_hex(resp.handshake_hash(), 32) == std::string(v::kHandshakeHash));
}

TEST_CASE("an initiator and a responder agree on keys") {
  crypto::X25519Key ipriv{}, ipub{}, rpriv{}, rpub{};
  REQUIRE(crypto::x25519_keypair(ipriv, ipub));
  REQUIRE(crypto::x25519_keypair(rpriv, rpub));

  Session init, resp;
  init.begin(Role::Initiator, ipriv, ipub, rpub);
  resp.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});

  std::uint8_t msg[256], out[256];
  std::size_t n = 0, m = 0;

  REQUIRE(init.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  CHECK(n == kMsg1Len);
  REQUIRE(resp.read_message(msg, n, out, sizeof(out), m) == Status::Ok);
  CHECK(m == 0);

  REQUIRE(resp.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  CHECK(n == kMsg2Len);
  REQUIRE(init.read_message(msg, n, out, sizeof(out), m) == Status::Ok);

  CHECK(init.handshake_done());
  CHECK(resp.handshake_done());

  const auto* hello = reinterpret_cast<const std::uint8_t*>("{\"type\":\"hello\"}");
  REQUIRE(init.seal(hello, 16, msg, sizeof(msg), n) == Status::Ok);
  CHECK(n == 16 + kOverhead);
  REQUIRE(resp.open(msg, n, out, sizeof(out), m) == Status::Ok);
  CHECK(std::string(reinterpret_cast<char*>(out), m) == "{\"type\":\"hello\"}");

  const auto* back = reinterpret_cast<const std::uint8_t*>("welcome");
  REQUIRE(resp.seal(back, 7, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(init.open(msg, n, out, sizeof(out), m) == Status::Ok);
  CHECK(std::string(reinterpret_cast<char*>(out), m) == "welcome");
}

TEST_CASE("a responder learns which static key knocked") {
  crypto::X25519Key ipriv{}, ipub{}, rpriv{}, rpub{};
  REQUIRE(crypto::x25519_keypair(ipriv, ipub));
  REQUIRE(crypto::x25519_keypair(rpriv, rpub));

  Session init, resp;
  init.begin(Role::Initiator, ipriv, ipub, rpub);
  resp.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});

  std::uint8_t msg[256], out[256];
  std::size_t n = 0, m = 0;
  REQUIRE(init.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(resp.read_message(msg, n, out, sizeof(out), m) == Status::Ok);

  // This is the moment the hub looks the caller up in its list of allowed keys.
  CHECK(std::memcmp(resp.peer_static().b, ipub.b, 32) == 0);
}

TEST_CASE("a tampered transport frame does not open") {
  crypto::X25519Key ipriv{}, ipub{}, rpriv{}, rpub{};
  REQUIRE(crypto::x25519_keypair(ipriv, ipub));
  REQUIRE(crypto::x25519_keypair(rpriv, rpub));

  Session init, resp;
  init.begin(Role::Initiator, ipriv, ipub, rpub);
  resp.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});
  std::uint8_t msg[256], out[256];
  std::size_t n = 0, m = 0;
  REQUIRE(init.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(resp.read_message(msg, n, out, sizeof(out), m) == Status::Ok);
  REQUIRE(resp.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(init.read_message(msg, n, out, sizeof(out), m) == Status::Ok);

  const auto* secret = reinterpret_cast<const std::uint8_t*>("turn the lock");
  REQUIRE(init.seal(secret, 13, msg, sizeof(msg), n) == Status::Ok);
  msg[3] = static_cast<std::uint8_t>(msg[3] ^ 0x01);

  m = 12345;
  CHECK(resp.open(msg, n, out, sizeof(out), m) == Status::BadMessage);
  CHECK(m == 0);

  // The session is finished. A channel that has been tampered with once does
  // not get to carry a command afterwards.
  std::uint8_t clean[256];
  std::size_t cn = 0;
  REQUIRE(init.seal(secret, 13, clean, sizeof(clean), cn) == Status::Ok);
  CHECK(resp.open(clean, cn, out, sizeof(out), m) == Status::BadMessage);
}

TEST_CASE("a replayed transport frame does not open") {
  crypto::X25519Key ipriv{}, ipub{}, rpriv{}, rpub{};
  REQUIRE(crypto::x25519_keypair(ipriv, ipub));
  REQUIRE(crypto::x25519_keypair(rpriv, rpub));

  Session init, resp;
  init.begin(Role::Initiator, ipriv, ipub, rpub);
  resp.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});
  std::uint8_t msg[256], out[256];
  std::size_t n = 0, m = 0;
  REQUIRE(init.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(resp.read_message(msg, n, out, sizeof(out), m) == Status::Ok);
  REQUIRE(resp.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(init.read_message(msg, n, out, sizeof(out), m) == Status::Ok);

  const auto* cmd = reinterpret_cast<const std::uint8_t*>("unlock");
  std::uint8_t frame[256];
  std::size_t fn = 0;
  REQUIRE(init.seal(cmd, 6, frame, sizeof(frame), fn) == Status::Ok);
  REQUIRE(resp.open(frame, fn, out, sizeof(out), m) == Status::Ok);

  // The same bytes again. The receiving counter has moved on, so the tag no
  // longer verifies — this is what stops someone recording "unlock" off the
  // wire and sending it again tomorrow.
  CHECK(resp.open(frame, fn, out, sizeof(out), m) == Status::BadMessage);
}

// Review Focus 1.
TEST_CASE("a session that exhausts its nonce refuses to seal") {
  crypto::X25519Key ipriv{}, ipub{}, rpriv{}, rpub{};
  REQUIRE(crypto::x25519_keypair(ipriv, ipub));
  REQUIRE(crypto::x25519_keypair(rpriv, rpub));

  TestSession init;
  Session resp;
  init.begin(Role::Initiator, ipriv, ipub, rpub);
  resp.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});
  std::uint8_t msg[256], out[256];
  std::size_t n = 0, m = 0;
  REQUIRE(init.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(resp.read_message(msg, n, out, sizeof(out), m) == Status::Ok);
  REQUIRE(resp.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
  REQUIRE(init.read_message(msg, n, out, sizeof(out), m) == Status::Ok);

  init.force_send_nonce(UINT64_MAX);
  const auto* data = reinterpret_cast<const std::uint8_t*>("x");

  n = 999;
  CHECK(init.seal(data, 1, msg, sizeof(msg), n) == Status::NonceExhausted);
  CHECK(n == 0);
  // And it stays refused: the counter never wraps back to a value it has
  // already used, because that would hand over the keystream.
  CHECK(init.seal(data, 1, msg, sizeof(msg), n) == Status::NonceExhausted);
}

// What the hub does on its socket: read message 1, then look the key up. The
// handshake proves the caller owns the key; the list decides whether that key
// may open the door. Those are two different questions, and Session answers
// only the first.
TEST_CASE("a responder refuses a static key that is not in the list") {
  crypto::X25519Key allowed_priv{}, allowed_pub{};
  crypto::X25519Key stranger_priv{}, stranger_pub{};
  crypto::X25519Key hub_priv{}, hub_pub{};
  REQUIRE(crypto::x25519_keypair(allowed_priv, allowed_pub));
  REQUIRE(crypto::x25519_keypair(stranger_priv, stranger_pub));
  REQUIRE(crypto::x25519_keypair(hub_priv, hub_pub));

  DeviceKeys list;
  REQUIRE(list.add(allowed_pub.b, "Anna's phone", DeviceKind::Phone, 1));

  std::uint8_t msg[256], out[256];
  std::size_t n = 0, m = 0;

  SUBCASE("a phone on the list gets in") {
    Session phone, hub;
    phone.begin(Role::Initiator, allowed_priv, allowed_pub, hub_pub);
    hub.begin(Role::Responder, hub_priv, hub_pub, crypto::X25519Key{});
    REQUIRE(phone.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
    REQUIRE(hub.read_message(msg, n, out, sizeof(out), m) == Status::Ok);
    CHECK(list.find(hub.peer_static().b) != nullptr);
  }

  SUBCASE("a phone that is not on the list does not") {
    Session phone, hub;
    phone.begin(Role::Initiator, stranger_priv, stranger_pub, hub_pub);
    hub.begin(Role::Responder, hub_priv, hub_pub, crypto::X25519Key{});
    REQUIRE(phone.write_message(nullptr, 0, msg, sizeof(msg), n) == Status::Ok);
    // The handshake itself succeeds — the stranger does own that key. It is
    // the list that says no.
    REQUIRE(hub.read_message(msg, n, out, sizeof(out), m) == Status::Ok);
    CHECK(list.find(hub.peer_static().b) == nullptr);

    // And the hub stops there: it never writes message 2, so the session
    // never reaches transport and nothing can be sent through it.
    CHECK_FALSE(hub.handshake_done());
    std::size_t sn = 0;
    const auto* data = reinterpret_cast<const std::uint8_t*>("x");
    CHECK(hub.seal(data, 1, msg, sizeof(msg), sn) == Status::NeedMore);
    CHECK(sn == 0);
  }
}

// Review Focus 3.
TEST_CASE("a truncated or oversized handshake message is refused") {
  crypto::X25519Key ipriv{}, ipub{}, rpriv{}, rpub{};
  REQUIRE(crypto::x25519_keypair(ipriv, ipub));
  REQUIRE(crypto::x25519_keypair(rpriv, rpub));

  // A genuine message 1 to cut up.
  std::uint8_t good[256];
  std::size_t good_len = 0;
  {
    Session phone;
    phone.begin(Role::Initiator, ipriv, ipub, rpub);
    REQUIRE(phone.write_message(nullptr, 0, good, sizeof(good), good_len) == Status::Ok);
    REQUIRE(good_len == kMsg1Len);
  }

  // Every length short of a whole message. The middle ones matter most: a
  // message of 33 bytes passes any check that only looks for the ephemeral
  // key, and the next step reads the 48-byte sealed static key — 47 bytes
  // past the end of the frame. The buffer here is sized to the message
  // exactly, so that read is off the end of an allocation and a sanitizer
  // sees it.
  const std::size_t lengths[] = {0, 1, 31, 32, 33, 50, 79, 80, kMsg1Len - 1};
  for (std::size_t len : lengths) {
    INFO("length ", len);
    Session hub;
    hub.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});
    std::vector<std::uint8_t> exact(good, good + len);
    std::uint8_t out[256];
    std::memset(out, 0xaa, sizeof(out));
    std::size_t m = 4242;
    CHECK(hub.read_message(exact.data(), len, out, sizeof(out), m) == Status::BadMessage);
    CHECK(m == 0);
    CHECK(out[0] == 0xaa);  // nothing was written
    CHECK_FALSE(hub.handshake_done());
  }

  // One byte too many. There is no length field to disagree with, so this one
  // is caught by the seal itself: the extra byte makes the payload section a
  // different length than the sender authenticated.
  {
    Session hub;
    hub.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});
    std::uint8_t longer[256];
    std::memcpy(longer, good, good_len);
    longer[good_len] = 0x00;
    std::uint8_t out[256];
    std::size_t m = 4242;
    CHECK(hub.read_message(longer, good_len + 1, out, sizeof(out), m) == Status::BadMessage);
    CHECK(m == 0);
    CHECK_FALSE(hub.handshake_done());
  }

  // A message 1 that is simply noise of the right length is refused too.
  {
    Session hub;
    hub.begin(Role::Responder, rpriv, rpub, crypto::X25519Key{});
    std::uint8_t junk[kMsg1Len];
    std::memset(junk, 0x42, sizeof(junk));
    std::uint8_t out[256];
    std::size_t m = 4242;
    CHECK(hub.read_message(junk, sizeof(junk), out, sizeof(out), m) == Status::BadMessage);
    CHECK(m == 0);
  }
}
