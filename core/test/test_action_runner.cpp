// ActionRunner: what goes out now, what waits, and what is taken back.
#include <cstddef>
#include <cstdint>

#include "core/action_runner.hpp"
#include "core/timer_table.hpp"
#include "doctest/doctest.h"
#include "hubproto/payload.hpp"

namespace {

using hubproto::Value;

core::Action step(std::uint16_t entity, std::uint32_t delay_s) {
  core::Action a{};
  a.entity = entity;
  a.attr = 0x01;
  a.value = Value::make_bool(true);
  a.delay_s = delay_s;
  return a;
}

struct Sink {
  int sent = 0;
  std::uint16_t last = 0;
  bool reachable = true;
};

bool send_fn(void* ctx, const core::Action& a) {
  auto* s = static_cast<Sink*>(ctx);
  if (!s->reachable) return false;
  ++s->sent;
  s->last = a.entity;
  return true;
}

struct Failures {
  int calls = 0;
  core::ActionFail why = core::ActionFail::NoRoom;
  std::uint16_t entity = 0;
};

void fail_fn(void* ctx, const core::Action& a, core::ActionFail why) {
  auto* f = static_cast<Failures*>(ctx);
  ++f->calls;
  f->why = why;
  f->entity = a.entity;
}

}  // namespace

TEST_CASE("actions with no delay go out at once, the rest are armed") {
  core::TimerTable<8> pending;
  Sink sink;
  core::ActionRunner<core::TimerTable<8>> runner(pending, &send_fn, &sink);

  core::ActionList l{};
  l.add(step(0x0100, 0));
  l.add(step(0x0101, 1800));

  CHECK(runner.run(3, false, nullptr, l, 1000, 0) == 1);
  CHECK(sink.sent == 1);
  CHECK(sink.last == 0x0100);
  CHECK(pending.active_count() == 1);
  CHECK(pending.has_owner(3));
}

TEST_CASE("running the same automation again restarts its countdown") {
  core::TimerTable<8> pending;
  Sink sink;
  core::ActionRunner<core::TimerTable<8>> runner(pending, &send_fn, &sink);

  core::ActionList l{};
  l.add(step(0x0101, 1800));

  runner.run(3, false, nullptr, l, 0, 0);
  REQUIRE(pending.active_count() == 1);
  CHECK(pending.get(0)->when_monotonic_ms == 1800000);

  runner.run(3, false, nullptr, l, 600000, 0);  // ten minutes later
  CHECK(pending.active_count() == 1);           // one countdown, not two
  const core::PendingAction* row = nullptr;
  for (std::size_t i = 0; i < 8; ++i) {
    if (pending.get(i) != nullptr) row = pending.get(i);
  }
  REQUIRE(row != nullptr);
  CHECK(row->when_monotonic_ms == 600000 + 1800000);
}

TEST_CASE("cancel takes away what was pending") {
  core::TimerTable<8> pending;
  Sink sink;
  core::ActionRunner<core::TimerTable<8>> runner(pending, &send_fn, &sink);

  core::ActionList l{};
  l.add(step(0x0101, 1800));
  runner.run(3, false, nullptr, l, 0, 0);
  REQUIRE(pending.has_owner(3));

  runner.cancel(3);
  CHECK_FALSE(pending.has_owner(3));
  CHECK(pending.active_count() == 0);
}

TEST_CASE("an action whose target is gone is reported, not sent into the void") {
  core::TimerTable<8> pending;
  Sink sink;
  sink.reachable = false;
  Failures failures;
  core::ActionRunner<core::TimerTable<8>> runner(pending, &send_fn, &sink);
  runner.set_fail_hook(&fail_fn, &failures);

  core::ActionList l{};
  l.add(step(0x0100, 0));
  runner.run(3, false, nullptr, l, 0, 0);

  CHECK(sink.sent == 0);
  CHECK(failures.calls == 1);
  CHECK(failures.why == core::ActionFail::GoneAway);
  CHECK(failures.entity == 0x0100);
}

TEST_CASE("when there is no room the action is reported, not dropped in silence") {
  core::TimerTable<1> pending;
  Sink sink;
  Failures failures;
  core::ActionRunner<core::TimerTable<1>> runner(pending, &send_fn, &sink);
  runner.set_fail_hook(&fail_fn, &failures);

  core::ActionList first{};
  first.add(step(0x0100, 60));
  REQUIRE(runner.run(1, false, nullptr, first, 0, 0) == 1);

  core::ActionList second{};
  second.add(step(0x0200, 60));
  CHECK(runner.run(2, false, nullptr, second, 0, 0) == 0);
  CHECK(failures.calls == 1);
  CHECK(failures.why == core::ActionFail::NoRoom);
  CHECK(failures.entity == 0x0200);
}

TEST_CASE("one automation's actions do not cancel another's") {
  core::TimerTable<8> pending;
  Sink sink;
  core::ActionRunner<core::TimerTable<8>> runner(pending, &send_fn, &sink);

  core::ActionList l{};
  l.add(step(0x0101, 1800));
  runner.run(1, false, nullptr, l, 0, 0);
  runner.run(2, false, nullptr, l, 0, 0);
  runner.run(1, false, nullptr, l, 1000, 0);

  CHECK(pending.has_owner(1));
  CHECK(pending.has_owner(2));
  CHECK(pending.active_count() == 2);
}

TEST_CASE("fire sends a due action, and says so when its target is gone") {
  core::TimerTable<8> pending;
  Sink sink;
  Failures failures;
  core::ActionRunner<core::TimerTable<8>> runner(pending, &send_fn, &sink);
  runner.set_fail_hook(&fail_fn, &failures);

  runner.fire(step(0x0300, 0));
  CHECK(sink.sent == 1);
  CHECK(sink.last == 0x0300);

  sink.reachable = false;
  runner.fire(step(0x0301, 0));
  CHECK(failures.calls == 1);
  CHECK(failures.why == core::ActionFail::GoneAway);
}
