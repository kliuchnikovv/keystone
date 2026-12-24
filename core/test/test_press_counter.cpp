// PressCounter: double and triple press, without slowing a single one down.
#include <cstdint>
#include <utility>
#include <vector>

#include "core/press_counter.hpp"
#include "doctest/doctest.h"

using core::Gesture;
using core::PressCounter;
using E = hubproto::attr::ButtonEvent;

TEST_CASE("without a double configured a press fires at once") {
  PressCounter c;
  const auto out = c.on_event(E::On, false, 1000);
  CHECK(out.fire);
  CHECK(out.gesture == Gesture::On);
  CHECK_FALSE(c.pending());
}

TEST_CASE("with a double configured a single press waits for the window") {
  PressCounter c;
  const auto out = c.on_event(E::On, true, 1000);
  CHECK_FALSE(out.fire);
  CHECK(c.pending());
  CHECK_FALSE(c.on_tick(1399).fire);  // the window is still open
  CHECK(c.pending());
}

TEST_CASE("a single press fires once the window closes") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::On, true, 1000).fire);
  const auto out = c.on_tick(1400);
  CHECK(out.fire);
  CHECK(out.gesture == Gesture::On);
  CHECK_FALSE(c.pending());
  CHECK_FALSE(c.on_tick(2000).fire);  // nothing fires twice
}

TEST_CASE("two presses inside the window make a double") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::On, true, 1000).fire);
  CHECK_FALSE(c.on_event(E::On, true, 1200).fire);  // still waiting: a third may follow
  CHECK(c.pending());
  const auto out = c.on_tick(1600);
  CHECK(out.fire);
  CHECK(out.gesture == Gesture::Double);
  CHECK_FALSE(c.pending());
}

TEST_CASE("three presses inside the window make a triple") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::On, true, 1000).fire);
  CHECK_FALSE(c.on_event(E::On, true, 1200).fire);
  const auto out = c.on_event(E::On, true, 1400);  // nothing to wait for: three is the most we count
  CHECK(out.fire);
  CHECK(out.gesture == Gesture::Triple);
  CHECK_FALSE(c.pending());
}

TEST_CASE("the window restarts on the second press") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::On, true, 1000).fire);
  CHECK_FALSE(c.on_event(E::On, true, 1399).fire);   // inside the window, which now restarts
  CHECK_FALSE(c.on_tick(1700).fire);                 // 1399 + 400 = 1799, still open
  const auto out = c.on_event(E::On, true, 1700);
  CHECK(out.fire);
  CHECK(out.gesture == Gesture::Triple);
}

TEST_CASE("a press after the window is a new single, not a double") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::On, true, 1000).fire);
  const auto late = c.on_event(E::On, true, 1500);  // the window closed at 1400
  CHECK(late.fire);
  CHECK(late.gesture == Gesture::On);  // the first press is reported, the late one starts over
  CHECK(c.pending());
  CHECK(c.on_tick(1900).gesture == Gesture::On);
}

TEST_CASE("a fourth press starts over") {
  PressCounter c;
  c.on_event(E::On, true, 1000);
  c.on_event(E::On, true, 1100);
  CHECK(c.on_event(E::On, true, 1200).gesture == Gesture::Triple);
  CHECK_FALSE(c.on_event(E::On, true, 1300).fire);  // a fresh run, waiting again
  CHECK(c.on_tick(1700).gesture == Gesture::On);
}

TEST_CASE("a press of the other button does not count toward the first") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::On, true, 1000).fire);
  const auto other = c.on_event(E::Off, true, 1100);
  CHECK(other.fire);
  CHECK(other.gesture == Gesture::On);  // the top key's pending single is flushed as itself
  CHECK(c.pending());                   // and the bottom key starts its own run
  CHECK(c.on_tick(1500).gesture == Gesture::Off);
}

TEST_CASE("a hold is not counted as a press") {
  PressCounter c;
  for (E ev : {E::Up, E::Down, E::Hold}) {
    PressCounter fresh;
    const auto out = fresh.on_event(ev, true, 1000);
    CHECK(out.fire);
    CHECK_FALSE(fresh.pending());
  }
  CHECK(c.on_event(E::Up, true, 1000).gesture == Gesture::Up);
}

TEST_CASE("a hold flushes a press that was waiting") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::On, true, 1000).fire);
  const auto hold = c.on_event(E::Up, true, 1100);
  CHECK(hold.fire);
  CHECK(hold.gesture == Gesture::On);  // the waiting press goes out first
  CHECK_FALSE(c.pending());
  CHECK(c.on_tick(1600).gesture == Gesture::Up);  // then the hold itself
}

TEST_CASE("idle and release are not gestures") {
  PressCounter c;
  CHECK_FALSE(c.on_event(E::Idle, true, 1000).fire);
  CHECK_FALSE(c.pending());
  const auto rel = c.on_event(E::Release, true, 1000);
  CHECK(rel.fire);  // release terminates a hold: the caller needs it, it is just not a gesture
  CHECK(rel.gesture == Gesture::Up);
  CHECK(rel.release);
}

TEST_CASE("the window matches the length of the event pulse") {
  CHECK(core::kMultiPressWindowMs == hubproto::attr::kButtonEventMs);
}

TEST_CASE("a release never overtakes the hold it ends") {
  // Press, then hold, then let go, all inside the counting window. The hold starts a dim
  // ramp and the release stops it — in that order. Let the release jump the queue and the
  // ramp starts after its own stop and walks the lamp to full with nobody left to stop it.
  using E = hubproto::attr::ButtonEvent;
  core::PressCounter c;
  std::vector<std::pair<core::Gesture, bool>> fired;  // gesture, is a release
  auto note = [&fired](const core::PressCounter::Out& o) {
    if (o.fire) fired.emplace_back(o.gesture, o.release);
  };

  note(c.on_event(E::On, true, 1000));       // held back: a double may follow
  note(c.on_event(E::Up, true, 1050));       // a hold: the press resolves, this waits
  note(c.on_event(E::Release, true, 1080));  // must not overtake the hold
  for (std::uint32_t t = 1100; t <= 1700; t += 50) note(c.on_tick(t));

  REQUIRE(fired.size() == 3);
  CHECK(fired[0].first == core::Gesture::On);
  CHECK_FALSE(fired[0].second);
  CHECK(fired[1].first == core::Gesture::Up);
  CHECK_FALSE(fired[1].second);
  CHECK(fired[2].second);  // the release, last
}
