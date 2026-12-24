// Action / ActionList: one step of an automation, with its own delay.
#include <cstddef>
#include <cstdint>

#include <cstring>

#include "core/action_list.hpp"
#include "core/rule_engine.hpp"
#include "core/schedule_table.hpp"
#include "core/timer_table.hpp"
#include "doctest/doctest.h"
#include "hubproto/payload.hpp"

namespace {
struct FakeDisp {
  bool send(std::uint16_t, std::uint8_t, const hubproto::Value&, std::uint32_t, std::uint16_t&) { return true; }
};
}  // namespace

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

TEST_CASE("every table says how big its blob can get, so a caller's buffer always fits") {
  // The buffer a caller sizes from kMaxSerializedSize must hold a full table of
  // worst-case entries: a blob that does not fit comes back as 0 written, and a
  // caller that then erases the key loses what the person set up.
  FakeDisp disp;
  core::RuleEngine<FakeDisp, 4> rules{disp, nullptr, nullptr};
  for (int i = 0; i < 4; ++i) {
    core::Rule r{};
    r.id = static_cast<std::uint8_t>(i + 1);
    std::strcpy(r.name, "fifteen chars!!");
    for (int k = 0; k < static_cast<int>(core::kMaxActions); ++k) {
      core::Action a{};
      a.entity = 0x0100;
      a.attr = 1;
      a.value = hubproto::Value::make_u32(1);
      CHECK(r.actions.add(a));
    }
    REQUIRE(rules.add_rule(r));
  }
  std::uint8_t buf[core::RuleEngine<FakeDisp, 4>::kMaxSerializedSize];
  CHECK(rules.save(buf, sizeof(buf)) > 0);

  core::ScheduleTable<4> sched;
  for (int i = 0; i < 4; ++i) {
    core::ActionList l;
    for (int k = 0; k < static_cast<int>(core::kMaxActions); ++k) {
      core::Action a{};
      a.entity = 0x0100;
      a.attr = 1;
      a.value = hubproto::Value::make_u32(1);
      CHECK(l.add(a));
    }
    REQUIRE(sched.add_point(l, 60, core::kEveryDay) >= 0);
  }
  std::uint8_t sbuf[core::ScheduleTable<4>::kMaxSerializedSize];
  CHECK(sched.save(sbuf, sizeof(sbuf)) > 0);

  core::TimerTable<4> timers;
  core::Action a{};
  a.entity = 0x0100;
  a.attr = 1;
  a.value = hubproto::Value::make_u32(1);
  a.delay_s = 600;
  for (int i = 0; i < 4; ++i) REQUIRE(timers.arm(static_cast<std::uint8_t>(i + 1), true, "fifteen chars!!", a, 1000) >= 0);
  std::uint8_t tbuf[core::TimerTable<4>::kMaxSerializedSize];
  CHECK(timers.save(tbuf, sizeof(tbuf), 1000) > 0);
}
