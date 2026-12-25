// What a stranger may spend of the hub's processor before it says who it is.
#include <doctest/doctest.h>

#include "core/handshake_budget.hpp"

namespace {

constexpr std::uint32_t kIpA = 0x0a000001;
constexpr std::uint32_t kIpB = 0x0a000002;

}  // namespace

TEST_CASE("the ceiling is the chip's own cost, not a round number") {
  // One IK handshake is four X25519 operations, about 700 ms on this chip. Five
  // in ten seconds already means the hub spends most of a window on strangers;
  // twelve would mean it does nothing else at all.
  // The hub must keep at least half its window for the home it already has.
  // Five passes (3.5 s of 10); the twelve this once allowed would not (8.4 s).
  CHECK(core::kHandshakesTotal * 700 * 2 <= static_cast<int>(core::kHandshakeWindowMs));
  // And a stranger can never reach the ceiling: some of it is the household's.
  CHECK(core::kHandshakesReserved > 0);
  CHECK(core::kHandshakesReserved < core::kHandshakesTotal);
}

TEST_CASE("one address cannot spend the whole budget") {
  core::HandshakeBudget b;
  int allowed = 0;
  for (int i = 0; i < 20; ++i) {
    if (b.allow(1000 + static_cast<std::uint32_t>(i), kIpA, false)) ++allowed;
  }
  CHECK(allowed == core::kHandshakesPerPeer);
  // And the household's own phone still gets in, from its own address.
  CHECK(b.allow(1100, kIpB, true));
}

TEST_CASE("a flood from many addresses cannot refill by evicting slots") {
  // The bug this test is written for: an unknown address took the
  // least-recently-used slot and its count was reset to zero — so an attacker
  // with more addresses than slots got a fresh allowance for each one and the
  // per-address limit meant nothing.
  core::HandshakeBudget b;
  int allowed = 0;
  for (std::uint32_t i = 0; i < 200; ++i) {
    if (b.allow(1000, 0x0b000000u + i, false)) ++allowed;
  }
  CHECK(allowed <= core::kHandshakesTotal);
}

TEST_CASE("strangers cannot starve a phone the hub already knows") {
  // The whole point of a per-address budget: the household's own phones must
  // still get in while somebody is hammering the port.
  core::HandshakeBudget b;
  for (std::uint32_t i = 0; i < 200; ++i) b.allow(1000, 0x0c000000u + i, false);
  CHECK(b.allow(1000, kIpA, true));
}

TEST_CASE("an address the hub cannot see shares one bucket") {
  // ip == 0 means "not known" — if every such caller got its own slot, the
  // per-address limit would be no limit at all for them.
  core::HandshakeBudget b;
  int allowed = 0;
  for (int i = 0; i < 20; ++i) {
    if (b.allow(1000, 0, false)) ++allowed;
  }
  CHECK(allowed == core::kHandshakesPerPeer);
}

TEST_CASE("the window reopens") {
  core::HandshakeBudget b;
  while (b.allow(1000, kIpA, false)) {
  }
  CHECK_FALSE(b.allow(1000, kIpA, false));
  CHECK(b.allow(1000 + core::kHandshakeWindowMs + 1, kIpA, false));
}
