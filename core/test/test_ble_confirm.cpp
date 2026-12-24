#include <doctest/doctest.h>

#include <cstdint>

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
  c.abandon(1'500);     // the phone disconnected
  c.tap(2'000);
  CHECK_FALSE(c.take(3'000, 7));
}

TEST_CASE("a press prompted by an interrupted pairing cannot approve a new one") {
  // The person was told to press the button for THEIR phone, and is walking to the hub. Their
  // phone drops on the way. If the hub simply forgot that request, somebody in range could
  // take its place, and the press — made in good faith, for a request that no longer exists —
  // would approve them instead. Ordering cannot catch it: the intruder's request really did
  // arrive before the press.
  BleConfirm c(60'000);
  c.pend(1'000, 7);        // the owner's phone asked, and was told to press
  c.abandon(1'500);        // it dropped
  c.pend(2'000, 8);        // somebody else asks
  c.tap(3'000);            // the owner presses, meaning it for their own phone
  CHECK_FALSE(c.take(4'000, 8));
}

TEST_CASE("asking twice does not clear the way past a refused clash") {
  // The clash refuses both, but if it only drops the held request, the intruder has merely to
  // ask again: with nothing held, the second ask is accepted and the owner's press — still on
  // its way, still meant for their own phone — lands on it. Refusing both has to mean nothing
  // is approved for that window, exactly as an interrupted pairing does.
  BleConfirm c(60'000);
  c.pend(1'000, 7);                                          // the owner asked, told to press
  CHECK(c.pend(1'500, 9) == BleConfirm::Pend::Conflict);     // somebody else asks: both refused
  CHECK(c.pend(2'000, 9) == BleConfirm::Pend::Interrupted);  // and asking again gains nothing
  c.tap(3'000);                                              // the owner presses
  CHECK_FALSE(c.take(4'000, 9));
  CHECK_FALSE(c.take(4'000, 7));
}

TEST_CASE("a slow walk to the hub does not hand the press to whoever asked meanwhile") {
  // Nobody presses the button the same second they are asked. If the request simply goes
  // stale while the person is walking, its place is free, and a request that slips into the
  // gap is waiting when the press lands — the third way into the same room, after a dropped
  // phone and a refused clash. A press answers the request that was pending when it happened,
  // or it answers nothing.
  BleConfirm c(60'000);
  c.pend(1'000, 7);                 // the owner asked, and was told to press
  c.pend(62'000, 9);                // the owner's request has gone stale; somebody else asks
  c.tap(63'000);                    // the owner presses, meaning it for their own phone
  CHECK_FALSE(c.take(64'000, 9));
}

TEST_CASE("after an interrupted pairing the hub asks for a wait, not for a press") {
  // Asking for a press it will refuse teaches the person that the button does nothing.
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.abandon(1'500);
  CHECK(c.pend(2'000, 8) == BleConfirm::Pend::Interrupted);
  CHECK(c.pend(2'000, 7) == BleConfirm::Pend::Interrupted);  // the same phone waits too
}

TEST_CASE("once the interrupted pairing is stale, pairing works again") {
  BleConfirm c(60'000);
  c.pend(1'000, 7);
  c.abandon(1'500);
  CHECK(c.pend(62'000, 8) == BleConfirm::Pend::Waiting);
  c.tap(63'000);
  CHECK(c.take(64'000, 8));
}

TEST_CASE("an interrupted pairing with nothing pending does not block anybody") {
  // A central that connects and leaves without asking for anything is not an interruption.
  BleConfirm c(60'000);
  c.abandon(1'000);
  CHECK(c.pend(1'500, 7) == BleConfirm::Pend::Waiting);
  c.tap(2'000);
  CHECK(c.take(2'500, 7));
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
