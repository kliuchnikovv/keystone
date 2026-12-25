// IdSpace: automation numbers, shared across rules, schedules and timers.
#include <cstdint>

#include "core/automation_id.hpp"
#include "doctest/doctest.h"

TEST_CASE("a fresh space hands out 1, 2, 3") {
  core::IdSpace s;
  auto none = [](void*, std::uint8_t) { return false; };
  CHECK(s.alloc(none, nullptr) == 1);
  CHECK(s.alloc(none, nullptr) == 2);
  CHECK(s.alloc(none, nullptr) == 3);
}

TEST_CASE("deleting the last automation does not hand its number to the next one") {
  core::IdSpace s;
  auto none = [](void*, std::uint8_t) { return false; };
  CHECK(s.alloc(none, nullptr) == 1);
  CHECK(s.alloc(none, nullptr) == 2);  // automation 2 is then deleted
  CHECK(s.alloc(none, nullptr) == 3);
}

TEST_CASE("the counter is restored from a blob header and continues") {
  core::IdSpace s;
  s.set_last(40);
  s.observe(41);  // a number met in a record
  auto none = [](void*, std::uint8_t) { return false; };
  CHECK(s.alloc(none, nullptr) == 42);
}

TEST_CASE("after a wrap it skips the numbers still in use") {
  core::IdSpace s;
  s.set_last(254);
  auto taken_one = [](void*, std::uint8_t id) { return id == 1; };
  CHECK(s.alloc(taken_one, nullptr) == 255);
  CHECK(s.alloc(taken_one, nullptr) == 2);  // 1 is taken, 0 is never handed out
}

TEST_CASE("a full space says so") {
  core::IdSpace s;
  auto all = [](void*, std::uint8_t) { return true; };
  CHECK(s.alloc(all, nullptr) == 0);
}
