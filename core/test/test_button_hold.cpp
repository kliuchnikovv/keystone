#include <doctest/doctest.h>

#include "core/button_hold.hpp"

using core::ButtonHold;

namespace {

// Feed the state machine `n` identical readings, returning the number of fires seen.
int run(ButtonHold& b, bool pressed, int n) {
  int fires = 0;
  for (int i = 0; i < n; ++i) {
    if (b.tick(pressed)) ++fires;
  }
  return fires;
}

}  // namespace

TEST_CASE("one hold past the threshold fires exactly once") {
  ButtonHold b(/*hold_ticks=*/5, /*debounce=*/2);
  CHECK(run(b, true, 20) == 1);  // plenty of ticks
  CHECK(b.has_fired());
}

TEST_CASE("a hold shorter than the threshold does not fire") {
  ButtonHold b(10, 2);
  CHECK(run(b, true, 5) == 0);
  CHECK_FALSE(b.has_fired());
  CHECK(run(b, false, 5) == 0);  // release, no fire
}

TEST_CASE("debounce swallows glitches before the hold counter starts") {
  ButtonHold b(5, 3);
  // A press that flaps: readings pressed, released, pressed, released, pressed, ...
  // Each flip resets debounce to 0, so held_ticks never grows.
  for (int i = 0; i < 20; ++i) {
    b.tick(i % 2 == 0);
  }
  CHECK(b.held_ticks() <= 1);
  CHECK_FALSE(b.has_fired());
}

TEST_CASE("after a fire the button must be released before another fire") {
  ButtonHold b(5, 2);
  CHECK(run(b, true, 10) == 1);  // one fire
  // Still pressed — no more fires, no matter how long we wait.
  CHECK(run(b, true, 100) == 0);
  // Release.
  CHECK(run(b, false, 5) == 0);
  CHECK_FALSE(b.is_pressed());
  // A second hold fires again.
  CHECK(run(b, true, 20) == 1);
}

TEST_CASE("a quick release then re-press within the hold window does not fire") {
  // The user held almost-but-not-quite long enough, let go, pressed again briefly — neither
  // alone is a 5-tick hold. Should not be treated as cumulative time.
  ButtonHold b(5, 2);
  CHECK(run(b, true, 4) == 0);
  CHECK(run(b, false, 3) == 0);
  CHECK(run(b, true, 4) == 0);
  CHECK_FALSE(b.has_fired());
}

TEST_CASE("reset returns to idle regardless of state") {
  ButtonHold b(5, 2);
  run(b, true, 10);
  REQUIRE(b.has_fired());
  b.reset();
  CHECK_FALSE(b.has_fired());
  CHECK_FALSE(b.is_pressed());
  CHECK(b.held_ticks() == 0);
  // And firing works again, from scratch.
  CHECK(run(b, true, 20) == 1);
}

TEST_CASE("zero debounce is accepted and still works") {
  ButtonHold b(5, 0);
  CHECK(run(b, true, 20) == 1);
}
