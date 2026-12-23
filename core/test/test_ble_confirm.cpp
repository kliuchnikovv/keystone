#include <doctest/doctest.h>

#include "core/ble_confirm.hpp"

using core::BleConfirm;

// 60 s window. Connections are identified by a number that is never reused.
TEST_CASE("a request nobody confirmed is not approved") {
  BleConfirm c(60'000);
  CHECK(c.pend(1'000, 7) == BleConfirm::Pend::Waiting);
  CHECK_FALSE(c.take(2'000, 7));
}

TEST_CASE("a press that came before the request does not approve it") {
  // Otherwise someone in range could arm the hub and wait: the owner's own press, made for
  // their phone, would answer a request sent a moment sooner by somebody else.
  BleConfirm c(60'000);
  c.tap(1'000);
  CHECK(c.pend(2'000, 7) == BleConfirm::Pend::Waiting);
  CHECK_FALSE(c.take(3'000, 7));
}

TEST_CASE("a press after the request approves it") {
  BleConfirm c(60'000);
  CHECK(c.pend(1'000, 7) == BleConfirm::Pend::Waiting);
  c.tap(2'000);
  CHECK(c.take(3'000, 7));
}

TEST_CASE("one press answers one request") {
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.tap(2'000);
  CHECK(c.take(3'000, 7));
  CHECK(c.pend(4'000, 7) == BleConfirm::Pend::Waiting);
  CHECK_FALSE(c.take(5'000, 7));  // the same press must not approve a second request
}

TEST_CASE("a press for one phone does not approve another") {
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.tap(2'000);
  CHECK_FALSE(c.take(3'000, 9));  // a different connection asking
}

TEST_CASE("two phones asking at once are both refused") {
  // A person at the hub cannot tell which phone their press would answer, so the hub answers
  // neither. An attacker can make pairing fail; they cannot make it approve them.
  BleConfirm c(60'000);
  CHECK(c.pend(1'000, 7) == BleConfirm::Pend::Waiting);
  CHECK(c.pend(1'500, 9) == BleConfirm::Pend::Conflict);
  c.tap(2'000);
  CHECK_FALSE(c.take(3'000, 7));
  CHECK_FALSE(c.take(3'000, 9));
}

TEST_CASE("a request older than the window is not approved") {
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.tap(70'000);
  CHECK_FALSE(c.take(70'500, 7));
}

TEST_CASE("a press older than the window is not an answer") {
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.tap(2'000);
  CHECK_FALSE(c.take(70'000, 7));
}

TEST_CASE("a request its asker abandoned is forgotten") {
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.forget();           // the phone disconnected
  c.tap(2'000);
  CHECK_FALSE(c.take(3'000, 7));
}

TEST_CASE("a phone that dropped mid-pairing does not lock the next one out") {
  // Without forgetting the abandoned request, the same phone coming back — a new connection,
  // so a new number — looks like a second phone, and is told another is pairing for a whole
  // minute. The person sees their own retry refused with a reason that is not true.
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.forget();
  CHECK(c.pend(2'000, 8) == BleConfirm::Pend::Waiting);
  c.tap(3'000);
  CHECK(c.take(4'000, 8));
}

TEST_CASE("connection 0 is never approved") {
  // 0 means "no connection asked"; it must not match a pending request.
  BleConfirm c(60'000);
  CHECK(c.pend(1'000, 0) == BleConfirm::Pend::Waiting);
  c.tap(2'000);
  CHECK_FALSE(c.take(3'000, 0));
}

TEST_CASE("the clock wrapping does not approve or refuse wrongly") {
  // now_ms wraps every 49 days; unsigned arithmetic has to carry the comparison.
  const std::uint32_t near_wrap = 0xFFFF'F000;
  BleConfirm c(60'000);
  c.pend(near_wrap, 7);
  c.tap(near_wrap + 1'000);   // wraps past zero
  CHECK(c.take(near_wrap + 2'000, 7));
}
