// DimRamp: brightness steps while a button is held.
#include <cstdint>

#include "core/dim_ramp.hpp"
#include "doctest/doctest.h"

using core::DimRamp;

TEST_CASE("a ramp steps up every 250 ms") {
  DimRamp r;
  r.start(0x0101, true, 100, 1000);
  CHECK(r.running());
  CHECK(r.entity() == 0x0101);
  CHECK_FALSE(r.tick(1249).send);  // the first step is due at 1250, not before
  const auto first = r.tick(1250);
  CHECK(first.send);
  CHECK(first.level == 125);
  CHECK_FALSE(r.tick(1400).send);
  const auto second = r.tick(1500);
  CHECK(second.send);
  CHECK(second.level == 150);
}

TEST_CASE("a ramp down steps down every 250 ms") {
  DimRamp r;
  r.start(0x0101, false, 100, 1000);
  const auto first = r.tick(1250);
  CHECK(first.send);
  CHECK(first.level == 75);
}

TEST_CASE("a ramp down stops at the floor") {
  DimRamp r;
  r.start(0x0101, false, 20, 1000);  // 20 -> 1, not 0: off is not a brightness
  const auto step = r.tick(1250);
  CHECK(step.send);
  CHECK(step.level == 1);
  CHECK_FALSE(r.running());          // the floor ends the ramp
  CHECK_FALSE(r.tick(1500).send);
}

TEST_CASE("a ramp up stops at the ceiling") {
  DimRamp r;
  r.start(0x0101, true, 240, 1000);
  const auto step = r.tick(1250);
  CHECK(step.send);
  CHECK(step.level == 254);
  CHECK_FALSE(r.running());
  CHECK_FALSE(r.tick(1500).send);
}

TEST_CASE("stop ends the ramp") {
  DimRamp r;
  r.start(0x0101, true, 100, 1000);
  r.stop();
  CHECK_FALSE(r.running());
  CHECK_FALSE(r.tick(1250).send);
}

TEST_CASE("a lost release cannot ramp for ever: the end of the range stops it") {
  DimRamp r;
  r.start(0x0101, true, 1, 1000);  // from the floor, the longest ramp there is
  std::uint32_t t = 1000;
  int steps = 0;
  while (r.running() && steps < 100) {
    t += 250;
    if (r.tick(t).send) ++steps;
  }
  CHECK_FALSE(r.running());
  CHECK(t - 1000 < DimRamp::kSafetyMs);  // 1..254 at 25 a step takes under three seconds
}

TEST_CASE("a step long overdue is dropped rather than sent late") {
  // The main loop can be away for seconds (an OTA write, a Wi-Fi reconnect). A hold that ended
  // while it was away must not come back as a brightness command.
  DimRamp r;
  r.start(0x0101, true, 100, 1000);
  const auto step = r.tick(6500);  // the first step was due at 1250; the release never arrived
  CHECK_FALSE(step.send);
  CHECK_FALSE(r.running());
  CHECK(r.entity() == 0);
}

TEST_CASE("a ramp that is not running sends nothing") {
  DimRamp r;
  CHECK_FALSE(r.running());
  CHECK_FALSE(r.tick(1000).send);
  CHECK(r.entity() == 0);
  r.stop();  // stopping something that never started is not an error
  CHECK_FALSE(r.running());
}

TEST_CASE("a new hold restarts the ramp on another device") {
  DimRamp r;
  r.start(0x0101, true, 100, 1000);
  r.start(0x0102, false, 200, 2000);
  CHECK(r.entity() == 0x0102);
  const auto step = r.tick(2250);
  CHECK(step.send);
  CHECK(step.level == 175);
}
