#include <doctest/doctest.h>

#include <cstring>
#include <string>

#include "core/device_keys.hpp"
#include "core/setup_mode.hpp"

using namespace core;

namespace {

// A key that differs from every other by one byte is the hardest case for a
// table that compares keys, so the tests use exactly that.
std::array<std::uint8_t, 32> key_n(std::uint8_t n) {
  std::array<std::uint8_t, 32> k{};
  for (std::size_t i = 0; i < k.size(); ++i) k[i] = static_cast<std::uint8_t>(i + n);
  return k;
}

}  // namespace

TEST_CASE("a key that was added is found, and an unknown key is not") {
  DeviceKeys keys;
  const auto mine = key_n(1);
  const auto stranger = key_n(2);

  CHECK(keys.count() == 0);
  REQUIRE(keys.add(mine.data(), "Anna's phone", DeviceKind::Phone, 1000));
  CHECK(keys.count() == 1);

  const DeviceKey* found = keys.find(mine.data());
  REQUIRE(found != nullptr);
  CHECK(std::string(found->name) == "Anna's phone");
  CHECK(found->kind == DeviceKind::Phone);
  CHECK(found->added_at == 1000);

  CHECK(keys.find(stranger.data()) == nullptr);
}

TEST_CASE("a removed key is no longer found") {
  DeviceKeys keys;
  const auto a = key_n(1);
  const auto b = key_n(2);
  REQUIRE(keys.add(a.data(), "one", DeviceKind::Phone, 10));
  REQUIRE(keys.add(b.data(), "two", DeviceKind::Browser, 20));

  REQUIRE(keys.remove(a.data()));
  CHECK(keys.find(a.data()) == nullptr);
  CHECK(keys.count() == 1);
  // The other one is untouched: losing a phone must not lock out the family.
  REQUIRE(keys.find(b.data()) != nullptr);
  CHECK(std::string(keys.find(b.data())->name) == "two");

  CHECK_FALSE(keys.remove(a.data()));  // already gone
}

TEST_CASE("the table fills up and refuses the ninth key") {
  DeviceKeys keys;
  for (std::uint8_t i = 0; i < kMaxDeviceKeys; ++i) {
    const auto k = key_n(static_cast<std::uint8_t>(i + 1));
    REQUIRE(keys.add(k.data(), "phone", DeviceKind::Phone, 1));
  }
  CHECK(keys.count() == kMaxDeviceKeys);

  const auto ninth = key_n(100);
  CHECK_FALSE(keys.add(ninth.data(), "one too many", DeviceKind::Phone, 2));
  CHECK(keys.count() == kMaxDeviceKeys);
  CHECK(keys.find(ninth.data()) == nullptr);
  // And nothing already allowed was pushed out to make room.
  const auto first = key_n(1);
  CHECK(keys.find(first.data()) != nullptr);
}

TEST_CASE("adding the same key twice replaces the name instead of taking a second slot") {
  DeviceKeys keys;
  const auto k = key_n(7);
  REQUIRE(keys.add(k.data(), "old name", DeviceKind::Phone, 100));
  REQUIRE(keys.add(k.data(), "new name", DeviceKind::Browser, 200));

  CHECK(keys.count() == 1);
  const DeviceKey* found = keys.find(k.data());
  REQUIRE(found != nullptr);
  CHECK(std::string(found->name) == "new name");
  CHECK(found->kind == DeviceKind::Browser);
  // Renaming a phone does not make it a newcomer.
  CHECK(found->added_at == 100);
}

TEST_CASE("touch records when a device was last seen") {
  DeviceKeys keys;
  const auto k = key_n(3);
  REQUIRE(keys.add(k.data(), "phone", DeviceKind::Phone, 500));
  CHECK(keys.find(k.data())->last_seen == 500);

  keys.touch(k.data(), 900);
  CHECK(keys.find(k.data())->last_seen == 900);

  const auto stranger = key_n(4);
  keys.touch(stranger.data(), 1000);  // must not add anything
  CHECK(keys.count() == 1);
}

TEST_CASE("save and load round-trip keeps every field") {
  DeviceKeys keys;
  const auto a = key_n(1);
  const auto b = key_n(2);
  REQUIRE(keys.add(a.data(), "Anna", DeviceKind::Phone, 111));
  REQUIRE(keys.add(b.data(), "the laptop", DeviceKind::Browser, 222));
  keys.touch(a.data(), 333);

  std::uint8_t blob[1024];
  const std::size_t n = keys.save(blob, sizeof(blob));
  REQUIRE(n > 0);

  DeviceKeys back;
  REQUIRE(back.load(blob, n));
  REQUIRE(back.count() == 2);

  const DeviceKey* ra = back.find(a.data());
  REQUIRE(ra != nullptr);
  CHECK(std::string(ra->name) == "Anna");
  CHECK(ra->kind == DeviceKind::Phone);
  CHECK(ra->added_at == 111);
  CHECK(ra->last_seen == 333);

  const DeviceKey* rb = back.find(b.data());
  REQUIRE(rb != nullptr);
  CHECK(std::string(rb->name) == "the laptop");
  CHECK(rb->kind == DeviceKind::Browser);
  CHECK(rb->added_at == 222);

  // An empty table saves and loads too, or a hub with no phones yet would
  // refuse to start.
  DeviceKeys empty;
  const std::size_t en = empty.save(blob, sizeof(blob));
  REQUIRE(en > 0);
  DeviceKeys loaded_empty;
  REQUIRE(loaded_empty.load(blob, en));
  CHECK(loaded_empty.count() == 0);
}

TEST_CASE("two different keys get different fingerprints, and the same key the same one") {
  const auto a = key_n(1);
  const auto b = key_n(2);
  char fa[20], fb[20], again[20];
  DeviceKeys::fingerprint(a.data(), fa);
  DeviceKeys::fingerprint(b.data(), fb);
  DeviceKeys::fingerprint(a.data(), again);

  CHECK(std::strcmp(fa, again) == 0);
  CHECK(std::strcmp(fa, fb) != 0);

  // The shape a person reads aloud: four groups of four.
  CHECK(std::strlen(fa) == 19);
  for (int i = 0; i < 19; ++i) {
    if (i == 4 || i == 9 || i == 14) {
      CHECK(fa[i] == '-');
    } else {
      INFO("character ", i, " is '", fa[i], "'");
      // Only characters nobody misreads: no 0/O, no 1/I/L.
      CHECK(std::strchr(kSetupAlphabet, fa[i]) != nullptr);
    }
  }
}

// Review Focus 2.
TEST_CASE("a corrupt blob loads as empty") {
  DeviceKeys keys;
  const auto a = key_n(1);
  const auto b = key_n(2);
  REQUIRE(keys.add(a.data(), "Anna", DeviceKind::Phone, 1));
  REQUIRE(keys.add(b.data(), "Boris", DeviceKind::Phone, 2));
  std::uint8_t blob[1024];
  const std::size_t n = keys.save(blob, sizeof(blob));
  REQUIRE(n > 0);

  SUBCASE("someone else's magic") {
    std::uint8_t bad[1024];
    std::memcpy(bad, blob, n);
    bad[0] = static_cast<std::uint8_t>(bad[0] ^ 0xff);
    DeviceKeys t;
    REQUIRE(t.add(a.data(), "was here", DeviceKind::Phone, 1));
    CHECK_FALSE(t.load(bad, n));
    // Empty, not half-full: a table that keeps whatever parsed before the
    // damage would let someone in who is not on the list.
    CHECK(t.count() == 0);
    CHECK(t.find(a.data()) == nullptr);
  }

  SUBCASE("a version we do not know") {
    std::uint8_t bad[1024];
    std::memcpy(bad, blob, n);
    bad[4] = 99;
    DeviceKeys t;
    REQUIRE(t.add(a.data(), "was here", DeviceKind::Phone, 1));
    CHECK_FALSE(t.load(bad, n));
    CHECK(t.count() == 0);
  }

  SUBCASE("cut off in the middle") {
    DeviceKeys t;
    REQUIRE(t.add(a.data(), "was here", DeviceKind::Phone, 1));
    CHECK_FALSE(t.load(blob, n - 7));
    CHECK(t.count() == 0);
  }

  SUBCASE("nothing at all") {
    DeviceKeys t;
    CHECK_FALSE(t.load(nullptr, 0));
    CHECK(t.count() == 0);
    CHECK_FALSE(t.load(blob, 2));
    CHECK(t.count() == 0);
  }

  SUBCASE("a count larger than the table holds") {
    std::uint8_t bad[1024];
    std::memcpy(bad, blob, n);
    bad[5] = 200;
    DeviceKeys t;
    CHECK_FALSE(t.load(bad, n));
    CHECK(t.count() == 0);
  }
}

TEST_CASE("revoking the key of the live session is allowed and reported") {
  // Review Focus 4. A phone revoking itself is a real thing to do: the person
  // is handing the phone on, or selling it, and is standing in the app at the
  // time. The hub must not refuse — nor quietly keep the key — and the caller
  // has to learn it happened so it can close that very socket.
  DeviceKeys keys;
  std::uint8_t mine[32], other[32];
  std::memset(mine, 0x11, sizeof(mine));
  std::memset(other, 0x22, sizeof(other));
  REQUIRE(keys.add(mine, "my phone", DeviceKind::Phone, 10));
  REQUIRE(keys.add(other, "spare", DeviceKind::Phone, 11));

  CHECK(keys.remove(mine));          // the caller is told, and closes the socket on this
  CHECK(keys.count() == 1);
  CHECK(keys.find(mine) == nullptr);  // and the key is really gone, not merely hidden
  CHECK(keys.find(other) != nullptr);

  // Revoking it a second time says so: nothing was removed, nothing to close.
  CHECK_FALSE(keys.remove(mine));
}

TEST_CASE("an emptied list still saves a readable blob") {
  // "Nobody is allowed" and "nobody was ever enrolled" are different states,
  // and the hub treats them differently: a fresh hub lets the first phone in
  // over clear text, a hub whose last phone was revoked must not. The only
  // thing that tells them apart is whether a blob exists at all, so an empty
  // table has to save one rather than nothing.
  DeviceKeys keys;
  std::uint8_t k[32];
  std::memset(k, 0x33, sizeof(k));
  REQUIRE(keys.add(k, "only phone", DeviceKind::Phone, 1));
  REQUIRE(keys.remove(k));
  CHECK(keys.count() == 0);

  std::uint8_t blob[DeviceKeys::kMaxBlob];
  const std::size_t n = keys.save(blob, sizeof(blob));
  CHECK(n > 0);

  DeviceKeys back;
  CHECK(back.load(blob, n));
  CHECK(back.count() == 0);
}

TEST_CASE("the fingerprint of a known key is a known string") {
  // A literal, because the app computes this too (app/src/devicekey.ts) and
  // the two must agree: the app recognises itself in the hub's device list by
  // deriving this from its own key. Checking only the shape would let the two
  // implementations drift apart and nobody would see it until a person looked
  // at a list where no phone was theirs. Cross-checked against an independent
  // implementation before it was written down.
  char fp[20];
  DeviceKeys::fingerprint(key_n(1).data(), fp);
  CHECK(std::string(fp) == "269K-44P5-MDH6-HFZS");
  DeviceKeys::fingerprint(key_n(2).data(), fp);
  CHECK(std::string(fp) == "24QX-3X45-9K3S-RQ8R");
}

TEST_CASE("a pending request does not take one of the three slots") {
  // Review Focus 5. The slot model, checked away from sockets: a hub with its
  // three clients AND a phone waiting to be let in is a legal state. If the
  // waiting phone took a slot, the person holding an allowed phone would be
  // locked out by a stranger knocking — which is the opposite of what the
  // queue is for.
  core::PendingDevice pending;
  CHECK_FALSE(pending.waiting());

  std::uint8_t first[32], second[32];
  std::memset(first, 0x41, sizeof(first));
  std::memset(second, 0x42, sizeof(second));

  pending.arrive(first, DeviceKind::Phone, 1000);
  CHECK(pending.waiting());
  CHECK(std::memcmp(pending.key(), first, 32) == 0);

  // One entry. A second knock replaces the first rather than queueing behind
  // it: the person is looking at the app now, and the phone in their hand is
  // the one that just knocked.
  pending.arrive(second, DeviceKind::Browser, 1001);
  CHECK(std::memcmp(pending.key(), second, 32) == 0);
  CHECK(pending.kind() == DeviceKind::Browser);

  // Ten minutes and it is gone, so an abandoned request does not sit there
  // forever waiting to be approved by somebody who has long since put the
  // phone down.
  CHECK(pending.waiting_at(1001 + 599));
  CHECK_FALSE(pending.waiting_at(1001 + 601));

  // Matching is by fingerprint, because that is all the app was shown.
  char fp[20];
  DeviceKeys::fingerprint(second, fp);
  CHECK(pending.matches(fp));
  CHECK_FALSE(pending.matches("ZZZZ-ZZZZ-ZZZZ-ZZZZ"));

  pending.clear();
  CHECK_FALSE(pending.waiting());
}

TEST_CASE("a list written by the older firmware still loads") {
  // The name field grew from 16 bytes to 31. If a v1 blob stopped loading, an
  // update would make the hub forget every device allowed into the home: the
  // household is locked out of its own house, with no way back but a cable.
  std::uint8_t blob[6 + 2 * 57] = {};
  blob[0] = 0x4b; blob[1] = 0x56; blob[2] = 0x44; blob[3] = 0x4b;  // "KVDK" little-endian
  blob[4] = 1;  // version 1
  blob[5] = 2;  // two devices
  for (std::size_t i = 0; i < 2; ++i) {
    std::uint8_t* e = blob + 6 + i * 57;
    for (std::size_t b = 0; b < 32; ++b) e[b] = static_cast<std::uint8_t>(i * 32 + b);
    const char* name = i == 0 ? "kitchen" : "anna";
    std::memcpy(e + 32, name, std::strlen(name));
    e[48] = static_cast<std::uint8_t>(i == 0 ? core::DeviceKind::Phone : core::DeviceKind::Browser);
    e[49] = 10;  // added_at = 10
    e[53] = 20;  // last_seen = 20
  }

  core::DeviceKeys keys;
  REQUIRE(keys.load(blob, sizeof(blob)));
  CHECK(keys.count() == 2);
  const core::DeviceKey* d = keys.at(0);
  REQUIRE(d != nullptr);
  CHECK(std::string(d->name) == "kitchen");
  CHECK(d->kind == core::DeviceKind::Phone);
  CHECK(d->added_at == 10);
  CHECK(d->last_seen == 20);
  d = keys.at(1);
  REQUIRE(d != nullptr);
  CHECK(std::string(d->name) == "anna");
  CHECK(d->kind == core::DeviceKind::Browser);

  // And it is written back in the new shape, so the longer name is available
  // from then on.
  std::uint8_t out[core::DeviceKeys::kMaxBlob] = {};
  const std::size_t n = keys.save(out, sizeof(out));
  REQUIRE(n > 0);
  CHECK(out[4] == core::DeviceKeys::kVersion);
  core::DeviceKeys again;
  REQUIRE(again.load(out, n));
  REQUIRE(again.at(0) != nullptr);
  CHECK(std::string(again.at(0)->name) == "kitchen");
}

// `last_seen` is stored in wall clock. Reading it against any other clock makes
// every phone look like it called a moment ago — which is the one thing this
// column exists to tell apart when somebody has to decide which phone to drop.
TEST_CASE("how long ago a device was seen is read from the clock it was written with") {
  SUBCASE("a device that has never connected is not 'seen just now'") {
    const auto s = core::seen_age(0, 1800000000u);
    CHECK(s.kind == core::SeenAge::Never);
  }
  SUBCASE("a hub whose clock is not set yet cannot answer") {
    // Before SNTP the hub's wall clock starts near the epoch, so the stored
    // stamp is in the future and the honest answer is that we do not know.
    const auto s = core::seen_age(1800000000u, 42u);
    CHECK(s.kind == core::SeenAge::ClockUnset);
  }
  SUBCASE("an hour ago is an hour ago") {
    const auto s = core::seen_age(1800000000u, 1800003600u);
    CHECK(s.kind == core::SeenAge::Seconds);
    CHECK(s.seconds == 3600u);
  }
  SUBCASE("a stamp from the future means the clock moved, not 'just now'") {
    const auto s = core::seen_age(1800003600u, 1800000000u);
    CHECK(s.kind == core::SeenAge::ClockUnset);
  }
}
