#include <doctest/doctest.h>

#include "core/last_seen.hpp"

using core::LastSeenT;
using core::is_activity;
using hubproto::DeviceType;
using hubproto::Value;
using hubproto::ValueType;

namespace {

Value v_bool(bool b) {
  Value v{};
  v.type = ValueType::Bool;
  v.len = 1;
  v.raw[0] = b ? 1 : 0;
  return v;
}
Value v_enum8(std::uint8_t x) {
  Value v{};
  v.type = ValueType::Enum8;
  v.len = 1;
  v.raw[0] = x;
  return v;
}
Value v_u16(std::uint16_t x) {
  Value v{};
  v.type = ValueType::U16;
  v.len = 2;
  v.raw[0] = static_cast<std::uint8_t>(x);
  v.raw[1] = static_cast<std::uint8_t>(x >> 8);
  return v;
}

}  // namespace

TEST_CASE("is_activity picks up positive occupancy, any button edge, any contact") {
  CHECK(is_activity(DeviceType::Occupancy, hubproto::attr::kOccupied, v_bool(true)));
  CHECK_FALSE(is_activity(DeviceType::Occupancy, hubproto::attr::kOccupied, v_bool(false)));
  CHECK_FALSE(is_activity(DeviceType::Occupancy, hubproto::attr::kBattery, v_bool(true)));

  CHECK(is_activity(DeviceType::Button, hubproto::attr::kEvent, v_enum8(1)));
  CHECK(is_activity(DeviceType::Button, hubproto::attr::kEvent, v_enum8(3)));
  CHECK_FALSE(is_activity(DeviceType::Button, hubproto::attr::kEvent, v_enum8(0)));

  CHECK(is_activity(DeviceType::Contact, hubproto::attr::kContact, v_bool(true)));
  CHECK(is_activity(DeviceType::Contact, hubproto::attr::kContact, v_bool(false)));

  // A power meter's keepalive must not reset last_seen.
  CHECK_FALSE(is_activity(DeviceType::Switch, hubproto::attr::kPowerW, v_u16(42)));
  // A phone's presence belongs to presence.hpp, not sensor last_seen.
  CHECK_FALSE(is_activity(DeviceType::Phone, hubproto::attr::kHome, v_bool(true)));
}

TEST_CASE("LastSeen reports age or 'never'") {
  LastSeenT<4> t;
  CHECK(t.size() == 0);
  CHECK(t.age(0x0100, 100) == LastSeenT<4>::kNever);

  CHECK(t.observe(0x0100, 100));
  CHECK(t.size() == 1);
  CHECK(t.age(0x0100, 100) == 0);
  CHECK(t.age(0x0100, 130) == 30);

  // Clock went backwards (e.g. SNTP correction): report 0, not a huge number.
  CHECK(t.age(0x0100, 50) == 0);

  // A second observation updates in place, not a new slot.
  CHECK(t.observe(0x0100, 200));
  CHECK(t.size() == 1);
  CHECK(t.age(0x0100, 205) == 5);

  // Unknown entity stays unknown.
  CHECK(t.age(0x0200, 300) == LastSeenT<4>::kNever);
}

TEST_CASE("LastSeen evicts the oldest row when full") {
  LastSeenT<2> t;
  CHECK(t.observe(0xA000, 10));
  CHECK(t.observe(0xA001, 20));
  CHECK(t.size() == 2);

  // Full: the oldest (A000@10) is evicted so A002 can be tracked.
  CHECK(t.observe(0xA002, 30));
  CHECK(t.size() == 2);
  CHECK(t.age(0xA000, 100) == LastSeenT<2>::kNever);
  CHECK(t.age(0xA001, 25) == 5);
  CHECK(t.age(0xA002, 40) == 10);
}

TEST_CASE("LastSeen forgets a specific entity") {
  LastSeenT<4> t;
  t.observe(0x0100, 1);
  t.observe(0x0200, 2);
  t.observe(0x0300, 3);

  t.forget(0x0200);
  CHECK(t.size() == 2);
  CHECK(t.age(0x0100, 10) == 9);
  CHECK(t.age(0x0200, 10) == LastSeenT<4>::kNever);
  CHECK(t.age(0x0300, 10) == 7);

  // Forgetting something not there is a no-op.
  t.forget(0x9999);
  CHECK(t.size() == 2);

  t.clear();
  CHECK(t.size() == 0);
  CHECK(t.age(0x0100, 10) == LastSeenT<4>::kNever);
}
