// Action / ActionList: one step of an automation, with its own delay.
#include <cstddef>
#include <cstdint>

#include "core/action_list.hpp"
#include "doctest/doctest.h"
#include "hubproto/payload.hpp"

TEST_CASE("an action survives a round trip through its wire form") {
  core::Action a{};
  a.entity = 0x0100;
  a.attr = 0x01;
  a.value = hubproto::Value::make_bool(false);
  a.delay_s = 1800;
  std::uint8_t buf[core::kActionWireSize];
  core::put_action(buf, a);
  core::Action back{};
  CHECK(core::get_action(buf, back));
  CHECK(back.entity == 0x0100);
  CHECK(back.attr == 0x01);
  CHECK(back.delay_s == 1800);
  CHECK(back.value == a.value);
}

TEST_CASE("a delay longer than seven days is refused") {
  core::Action a{};
  a.value = hubproto::Value::make_bool(true);
  a.delay_s = core::kMaxActionDelayS + 1;
  std::uint8_t buf[core::kActionWireSize];
  core::put_action(buf, a);
  core::Action back{};
  CHECK_FALSE(core::get_action(buf, back));
}

TEST_CASE("an unknown value type is refused") {
  std::uint8_t buf[core::kActionWireSize] = {};
  buf[3] = 0xEE;  // value type
  core::Action back{};
  CHECK_FALSE(core::get_action(buf, back));
}

TEST_CASE("a list takes eight actions and no more") {
  core::ActionList l{};
  core::Action a{};
  a.value = hubproto::Value::make_bool(true);
  for (std::size_t i = 0; i < core::kMaxActions; ++i) CHECK(l.add(a));
  CHECK_FALSE(l.add(a));
  CHECK(l.count == core::kMaxActions);
  CHECK(core::action_list_wire_size(l) == 1 + core::kMaxActions * core::kActionWireSize);
}
