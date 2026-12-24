#include <doctest/doctest.h>

#include "core/button_tap.hpp"

using core::ButtonTap;

namespace {

// Feed the same reading for n ticks, returning how many times it fired.
int feed(ButtonTap& t, bool pressed, int n) {
  int fires = 0;
  for (int i = 0; i < n; ++i) {
    if (t.tick(pressed)) ++fires;
  }
  return fires;
}

}  // namespace

// 20 Hz, a tap is anything shorter than 1.5 s: max_ticks = 30, debounce = 2.
TEST_CASE("a short press fires once, on release") {
  ButtonTap tap(30, 2);
  CHECK(feed(tap, true, 10) == 0);  // nothing while the finger is down
  CHECK(feed(tap, false, 5) == 1);  // the release is the tap
}

TEST_CASE("a long hold is not a tap") {
  // The same button opens setup mode on a 5 s hold. If a hold also counted as a tap, holding
  // it would both open setup mode and confirm a pairing nobody asked to confirm.
  ButtonTap tap(30, 2);
  CHECK(feed(tap, true, 120) == 0);
  CHECK(feed(tap, false, 10) == 0);
}

TEST_CASE("contact bounce on the way down is not a tap") {
  ButtonTap tap(30, 2);
  int fires = 0;
  for (int i = 0; i < 6; ++i) fires += tap.tick(i % 2 == 0) ? 1 : 0;  // chattering
  CHECK(fires == 0);
}

TEST_CASE("two taps fire twice") {
  ButtonTap tap(30, 2);
  CHECK(feed(tap, true, 8) == 0);
  CHECK(feed(tap, false, 8) == 1);
  CHECK(feed(tap, true, 8) == 0);
  CHECK(feed(tap, false, 8) == 1);
}

TEST_CASE("a press that is still down at the limit can never become a tap") {
  // Crossing the limit disarms it: letting go at 2 s must not confirm anything.
  ButtonTap tap(30, 2);
  CHECK(feed(tap, true, 40) == 0);
  CHECK(feed(tap, false, 10) == 0);
}

TEST_CASE("a tap that is never released does not fire") {
  ButtonTap tap(30, 2);
  CHECK(feed(tap, true, 20) == 0);
}
