// ButtonMap: what each press of a remote does.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/button_map.hpp"
#include "doctest/doctest.h"

using core::ButtonMap;
using core::Gesture;
using core::Op;
using E = hubproto::attr::ButtonEvent;

namespace {

using Map = ButtonMap<4>;  // a small table, so "full" is cheap to reach

Map::Binding toggle(std::uint16_t target) {
  Map::Binding b;
  b.op = Op::Toggle;
  b.entity = target;
  return b;
}

Map::Binding set_on(std::uint16_t target) {
  Map::Binding b;
  b.op = Op::Set;
  b.entity = target;
  b.attr = hubproto::attr::kOnOff;
  b.value = hubproto::Value::make_bool(true);
  return b;
}

}  // namespace

TEST_CASE("a gesture round-trips through the wire's event code") {
  const Gesture all[] = {Gesture::On,   Gesture::Off,  Gesture::Press,  Gesture::Up,
                         Gesture::Down, Gesture::Hold, Gesture::Double, Gesture::Triple};
  for (Gesture g : all) {
    Gesture back{};
    CHECK(core::gesture_of(core::event_of(g), back));
    CHECK(back == g);
  }
  Gesture ignored{};
  CHECK_FALSE(core::gesture_of(E::Release, ignored));  // release terminates a hold, it is not a gesture
  CHECK_FALSE(core::gesture_of(E::Idle, ignored));
}

TEST_CASE("a gesture round-trips through its wire name") {
  const Gesture all[] = {Gesture::On,   Gesture::Off,  Gesture::Press,  Gesture::Up,
                         Gesture::Down, Gesture::Hold, Gesture::Double, Gesture::Triple};
  for (Gesture g : all) {
    Gesture back{};
    CHECK(core::gesture_from_name(core::gesture_name(g), back));
    CHECK(back == g);
  }
  CHECK(std::strcmp(core::gesture_name(Gesture::Double), "double") == 0);
  Gesture ignored{};
  CHECK_FALSE(core::gesture_from_name("release", ignored));
  CHECK_FALSE(core::gesture_from_name("", ignored));
  CHECK_FALSE(core::gesture_from_name(nullptr, ignored));
}

TEST_CASE("only double and triple are synthesized") {
  CHECK(core::is_native_gesture(Gesture::On));
  CHECK(core::is_native_gesture(Gesture::Hold));
  CHECK_FALSE(core::is_native_gesture(Gesture::Double));
  CHECK_FALSE(core::is_native_gesture(Gesture::Triple));
}

TEST_CASE("a function is stored and read back per gesture") {
  Map m;
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  const Map::Button* b = m.find(0x0100);
  REQUIRE(b != nullptr);
  CHECK(b->entity_id == 0x0100);
  CHECK(b->gestures[static_cast<std::size_t>(Gesture::On)].op == Op::Toggle);
  CHECK(b->gestures[static_cast<std::size_t>(Gesture::On)].entity == 0x0101);
  CHECK(b->gestures[static_cast<std::size_t>(Gesture::Off)].op == Op::None);
  CHECK(m.active_count() == 1);
}

TEST_CASE("the table fills up and says so") {
  Map m;
  for (std::uint16_t i = 0; i < 4; ++i) {
    CHECK(m.set(static_cast<std::uint16_t>(0x0100 + i), Gesture::On, toggle(0x0200)) == Map::Err::Ok);
  }
  CHECK(m.active_count() == 4);
  CHECK(m.set(0x0200, Gesture::On, toggle(0x0201)) == Map::Err::Full);
}

TEST_CASE("a direct binding refuses a synthesized double") {
  Map m;
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::Ok);
  Map::Binding d = toggle(0x0101);
  CHECK(m.set(0x0100, Gesture::Double, d) == Map::Err::BoundExcludesSynth);
  CHECK(m.set(0x0100, Gesture::Triple, d) == Map::Err::BoundExcludesSynth);
}

TEST_CASE("a direct binding allows a native double") {
  Map m;
  CHECK(m.note_seen(0x0100, E::Double));  // the device sends it itself
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::Ok);
  CHECK(m.set(0x0100, Gesture::Double, toggle(0x0101)) == Map::Err::BoundExcludesActions);
  m.unbind(0x0100);
  CHECK(m.set(0x0100, Gesture::Double, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::ActionsExcludeBound);
}

TEST_CASE("a direct binding refuses functions on native gestures") {
  Map m;
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::Ok);
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::BoundExcludesActions);
}

TEST_CASE("functions on native gestures refuse a direct binding") {
  Map m;
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::ActionsExcludeBound);
  CHECK(m.clear(0x0100, Gesture::On));
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::Ok);
}

TEST_CASE("sole_target is the one device every function points at") {
  Map m;
  CHECK(m.set(0x0100, Gesture::On, set_on(0x0101)) == Map::Err::Ok);
  CHECK(m.set(0x0100, Gesture::Off, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.sole_target(0x0100) == 0x0101);
}

TEST_CASE("sole_target is zero when functions point at two devices") {
  Map m;
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.set(0x0100, Gesture::Off, toggle(0x0102)) == Map::Err::Ok);
  CHECK(m.sole_target(0x0100) == 0);
}

TEST_CASE("sole_target ignores a scene, which is not a device") {
  Map m;
  Map::Binding sc;
  sc.op = Op::Scene;
  sc.entity = core::kSceneTarget;
  sc.attr = 7;
  CHECK(m.set(0x0100, Gesture::On, sc) == Map::Err::Ok);
  CHECK(m.sole_target(0x0100) == 0);
}

TEST_CASE("sole_target is the bound device when the remote is bound") {
  Map m;
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::Ok);
  CHECK(m.sole_target(0x0100) == 0x0101);
}

TEST_CASE("sole_target is zero for a button nobody has set up") {
  Map m;
  CHECK(m.note_seen(0x0100, E::On));
  CHECK(m.sole_target(0x0100) == 0);
}

TEST_CASE("seen remembers which codes the device actually sent") {
  Map m;
  CHECK(m.note_seen(0x0100, E::On));
  CHECK_FALSE(m.note_seen(0x0100, E::On));  // already known
  CHECK(m.note_seen(0x0100, E::Up));
  const Map::Button* b = m.find(0x0100);
  REQUIRE(b != nullptr);
  CHECK((b->seen & core::seen_bit(E::On)) != 0);
  CHECK((b->seen & core::seen_bit(E::Up)) != 0);
  CHECK((b->seen & core::seen_bit(E::Off)) == 0);
  CHECK_FALSE(m.note_seen(0x0100, E::Idle));  // idle is the pulse coming back, not a gesture
}

TEST_CASE("wants_synthesis is true only while a double or triple is configured") {
  Map m;
  CHECK_FALSE(m.wants_synthesis(0x0100));
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  CHECK_FALSE(m.wants_synthesis(0x0100));
  CHECK(m.set(0x0100, Gesture::Double, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.wants_synthesis(0x0100));
  CHECK(m.clear(0x0100, Gesture::Double));
  CHECK_FALSE(m.wants_synthesis(0x0100));
}

TEST_CASE("the table survives save and load") {
  Map m;
  CHECK(m.note_seen(0x0100, E::On));
  CHECK(m.set(0x0100, Gesture::On, set_on(0x0101)) == Map::Err::Ok);
  CHECK(m.set(0x0100, Gesture::Up, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.bind(0x0200, 0x0201) == Map::Err::Ok);

  std::uint8_t buf[1024];
  const std::size_t n = m.save(buf, sizeof(buf));
  REQUIRE(n > 0);

  Map other;
  REQUIRE(other.load(buf, n));
  CHECK(other.active_count() == 2);
  const Map::Button* b = other.find(0x0100);
  REQUIRE(b != nullptr);
  CHECK((b->seen & core::seen_bit(E::On)) != 0);
  const Map::Binding& on = b->gestures[static_cast<std::size_t>(Gesture::On)];
  CHECK(on.op == Op::Set);
  CHECK(on.entity == 0x0101);
  CHECK(on.attr == hubproto::attr::kOnOff);
  CHECK(on.value == hubproto::Value::make_bool(true));
  CHECK(b->gestures[static_cast<std::size_t>(Gesture::Up)].op == Op::Toggle);
  const Map::Button* bound = other.find(0x0200);
  REQUIRE(bound != nullptr);
  CHECK(bound->bound_to == 0x0201);
}

TEST_CASE("save refuses a buffer that is too small") {
  Map m;
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  std::uint8_t tiny[8];
  CHECK(m.save(tiny, sizeof(tiny)) == 0);
}

TEST_CASE("a corrupt blob is refused and leaves the table empty") {
  Map seed;
  CHECK(seed.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  std::uint8_t good[1024];
  const std::size_t n = seed.save(good, sizeof(good));
  REQUIRE(n > 0);

  SUBCASE("a bad magic") {
    std::uint8_t bad[1024];
    std::memcpy(bad, good, n);
    bad[0] ^= 0xFF;
    Map m;
    CHECK_FALSE(m.load(bad, n));
    CHECK(m.active_count() == 0);
  }
  SUBCASE("a bad version") {
    std::uint8_t bad[1024];
    std::memcpy(bad, good, n);
    bad[2] = 99;
    Map m;
    CHECK_FALSE(m.load(bad, n));
    CHECK(m.active_count() == 0);
  }
  SUBCASE("a truncated buffer") {
    Map m;
    CHECK_FALSE(m.load(good, n - 1));
    CHECK(m.active_count() == 0);
  }
  SUBCASE("more buttons than the table holds") {
    std::uint8_t bad[1024];
    std::memcpy(bad, good, n);
    bad[4] = 99;
    Map m;
    CHECK_FALSE(m.load(bad, n));
    CHECK(m.active_count() == 0);
  }
  SUBCASE("an unknown op byte") {
    std::uint8_t bad[1024];
    std::memcpy(bad, good, n);
    bad[Map::kHeaderSize + 6] = 42;  // the first binding's op
    Map m;
    CHECK_FALSE(m.load(bad, n));
    CHECK(m.active_count() == 0);
  }
  SUBCASE("nothing at all") {
    Map m;
    CHECK_FALSE(m.load(nullptr, 0));
    CHECK_FALSE(m.load(good, 0));
    CHECK(m.active_count() == 0);
  }
  SUBCASE("a load that fails leaves what was already there") {
    Map m;
    CHECK(m.set(0x0300, Gesture::On, toggle(0x0301)) == Map::Err::Ok);
    CHECK_FALSE(m.load(good, n - 1));
    CHECK(m.active_count() == 1);
    CHECK(m.find(0x0300) != nullptr);
  }
}

TEST_CASE("forget drops a button whose entity is gone") {
  Map m;
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.forget(0x0100));
  CHECK(m.find(0x0100) == nullptr);
  CHECK(m.active_count() == 0);
  CHECK_FALSE(m.forget(0x0100));  // already gone
}

TEST_CASE("a button nobody has heard from has no record") {
  Map m;
  CHECK(m.find(0x0100) == nullptr);
  CHECK(m.sole_target(0x0100) == 0);
  CHECK_FALSE(m.has_native_actions(0x0100));
  CHECK_FALSE(m.clear(0x0100, Gesture::On));
  CHECK(m.save(nullptr, 0) == 0);
}

TEST_CASE("a device that is gone takes its functions with it") {
  // Entity ids are recycled: a Zigbee device gets its id back on a re-pair, and a Matter id is
  // handed to the next node that joins. A gesture still pointing at a dead id would, once a
  // different device holds it, switch the wrong thing.
  Map m;
  CHECK(m.set(0x0100, Gesture::On, toggle(0x0101)) == Map::Err::Ok);
  CHECK(m.set(0x0100, Gesture::Off, toggle(0x0102)) == Map::Err::Ok);
  CHECK(m.forget_target(0x0101));
  const Map::Button* b = m.find(0x0100);
  REQUIRE(b != nullptr);
  CHECK(b->gestures[static_cast<std::size_t>(Gesture::On)].op == Op::None);
  CHECK(b->gestures[static_cast<std::size_t>(Gesture::Off)].entity == 0x0102);  // untouched
  CHECK_FALSE(m.forget_target(0x0101));  // nothing left to drop
  CHECK(m.find(0x0100) != nullptr);      // the remote itself stays
}

TEST_CASE("a bound device that is gone takes the binding with it") {
  Map m;
  CHECK(m.bind(0x0100, 0x0101) == Map::Err::Ok);
  CHECK(m.forget_target(0x0101));
  CHECK(m.find(0x0100)->bound_to == 0);
  CHECK(m.sole_target(0x0100) == 0);
}

TEST_CASE("the table says which scenes its buttons apply") {
  Map m;
  Map::Binding sc;
  sc.op = Op::Scene;
  sc.entity = core::kSceneTarget;
  sc.attr = 7;
  CHECK(m.set(0x0100, Gesture::On, sc) == Map::Err::Ok);
  CHECK(m.uses_scene(7));
  CHECK_FALSE(m.uses_scene(8));
  CHECK(m.clear(0x0100, Gesture::On));
  CHECK_FALSE(m.uses_scene(7));
}

TEST_CASE("ButtonMap says whether a remote is bound straight to a device") {
  // The hub counts repeats only while someone can use them. A bound remote acts on the device
  // itself, so a counted double has nothing it could be given to — the setup screen must be
  // able to ask, rather than invite the person into an assignment that is refused.
  Map m;
  CHECK(m.is_bound(0x0104) == false);  // nothing known about it yet
  REQUIRE(m.bind(0x0104, 0x0103) == Map::Err::Ok);
  CHECK(m.is_bound(0x0104) == true);
  CHECK(m.is_bound(0x0105) == false);
  m.unbind(0x0104);
  CHECK(m.is_bound(0x0104) == false);
}

TEST_CASE("ButtonMap forgets the keys that switched a group that is gone") {
  // Group ids are handed out again. A key still pointing at a dead id would switch whatever
  // group is made next — a light in another room, as far as its owner is concerned.
  Map m;
  m.note_seen(0x0100, hubproto::attr::ButtonEvent::On);
  m.note_seen(0x0100, hubproto::attr::ButtonEvent::Off);
  Map::Binding g;
  g.op = core::Op::Toggle;
  g.entity = core::kGroupTarget;
  g.attr = 5;
  REQUIRE(m.set(0x0100, core::Gesture::On, g) == Map::Err::Ok);
  Map::Binding other;
  other.op = core::Op::Toggle;
  other.entity = 0x0101;
  REQUIRE(m.set(0x0100, core::Gesture::Off, other) == Map::Err::Ok);

  CHECK(m.forget_group(5));
  CHECK_FALSE(m.forget_group(5));  // nothing left to forget
  CHECK_FALSE(m.uses_group(5));
  const auto* b = m.find(0x0100);
  REQUIRE(b != nullptr);
  CHECK(b->gestures[static_cast<std::size_t>(core::Gesture::On)].op == core::Op::None);
  // The key that switches a device is untouched.
  CHECK(b->gestures[static_cast<std::size_t>(core::Gesture::Off)].op == core::Op::Toggle);
}

TEST_CASE("a remote can be bound straight to a group, and the binding is not a device") {
  Map m;
  REQUIRE(m.bind_group(0x0100, 4) == Map::Err::Ok);
  CHECK(m.is_bound(0x0100));
  CHECK(m.bound_group(0x0100) == 4);
  // A group is not one device: the remote belongs in the room, not in a device's menu.
  CHECK(m.sole_target(0x0100) == 0);
  CHECK(m.uses_group(4));
  // Binding it to a device afterwards leaves no group behind.
  REQUIRE(m.bind(0x0100, 0x0101) == Map::Err::Ok);
  CHECK(m.bound_group(0x0100) == 0);
  CHECK_FALSE(m.uses_group(4));
  CHECK(m.sole_target(0x0100) == 0x0101);
  // And back to a group, then loose.
  REQUIRE(m.bind_group(0x0100, 4) == Map::Err::Ok);
  m.unbind(0x0100);
  CHECK_FALSE(m.is_bound(0x0100));
  CHECK(m.bound_group(0x0100) == 0);
  CHECK(m.bind_group(0x0100, 0) == Map::Err::NoButton);  // there is no group 0
}

TEST_CASE("a group that is gone takes the keys bound straight to it with it") {
  Map m;
  REQUIRE(m.bind_group(0x0100, 6) == Map::Err::Ok);
  REQUIRE(m.bind(0x0101, 0x0200) == Map::Err::Ok);
  CHECK(m.forget_group(6));
  CHECK_FALSE(m.is_bound(0x0100));
  CHECK(m.bound_group(0x0100) == 0);
  CHECK(m.is_bound(0x0101));  // the one bound to a device is untouched
}

TEST_CASE("a group binding survives save and load, and an older table still loads") {
  Map m;
  m.note_seen(0x0100, hubproto::attr::ButtonEvent::On);
  REQUIRE(m.bind_group(0x0100, 9) == Map::Err::Ok);
  REQUIRE(m.bind(0x0101, 0x0200) == Map::Err::Ok);
  std::uint8_t buf[Map::kHeaderSize + 4 * Map::kButtonWire] = {};
  const std::size_t n = m.save(buf, sizeof(buf));
  REQUIRE(n > 0);
  Map back;
  REQUIRE(back.load(buf, n));
  CHECK(back.bound_group(0x0100) == 9);
  CHECK(back.is_bound(0x0100));
  CHECK(back.sole_target(0x0101) == 0x0200);

  // A table written by the hub before groups could be bound: one button, bound to a device,
  // and no group byte. It has to come back bound — the lamp it switches must keep switching.
  std::uint8_t v1[Map::kHeaderSize + Map::kButtonWireV1] = {};
  v1[0] = static_cast<std::uint8_t>(Map::kMagic & 0xFF);
  v1[1] = static_cast<std::uint8_t>(Map::kMagic >> 8);
  v1[2] = Map::kVersionNoGroup;
  v1[4] = 1;
  v1[Map::kHeaderSize] = 0x00;      // entity 0x0100
  v1[Map::kHeaderSize + 1] = 0x01;
  v1[Map::kHeaderSize + 4] = 0x00;  // bound to 0x0200
  v1[Map::kHeaderSize + 5] = 0x02;
  Map old;
  REQUIRE(old.load(v1, sizeof(v1)));
  CHECK(old.sole_target(0x0100) == 0x0200);
  CHECK(old.bound_group(0x0100) == 0);

  // Half a group binding is refused: a key that switches a group nobody named is worse than
  // an error, because the app would say it works.
  std::uint8_t half[Map::kHeaderSize + 4 * Map::kButtonWire] = {};
  const std::size_t written = m.save(half, sizeof(half));
  REQUIRE(written > 0);
  half[Map::kHeaderSize + 6] = 0;  // the group id, gone; bound_to still says "a group"
  Map broken;
  CHECK_FALSE(broken.load(half, written));
}
