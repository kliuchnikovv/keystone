// Counting bad sign-in attempts when one attacker has many addresses.
#include <doctest/doctest.h>

#include "core/failure_lockout.hpp"

TEST_CASE("one address is locked out after enough failures") {
  core::FailureLockout l;
  for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(1000, 7, 7);
  CHECK(l.locked(1000, 7, 7));
  CHECK_FALSE(l.locked(1000, 9, 9));
}

TEST_CASE("rotating addresses inside one prefix does not refill the allowance") {
  // The bug this is written for: keying only on the full address gave an
  // attacker holding a /64 — which is what a single machine is routinely
  // handed — a fresh allowance for each of 2^64 addresses, so the lockout
  // protected nothing against the one attacker it exists for.
  core::FailureLockout l;
  const std::uint32_t prefix = 42;
  for (std::uint32_t i = 0; i < 200; ++i) l.note(1000, prefix, 1000 + i);
  CHECK(l.locked(1000, prefix, 999999));
  // A different prefix is a different peer and is not punished for it.
  CHECK_FALSE(l.locked(1000, 43, 1));
}

TEST_CASE("a flood from many prefixes still meets a limit") {
  // Otherwise an attacker with many /64s walks past the lockout entirely.
  core::FailureLockout l;
  for (std::uint32_t i = 0; i < 500; ++i) l.note(1000, 100 + i, 100 + i);
  CHECK(l.locked(1000, 99999, 99999));
}

TEST_CASE("a live lockout is never evicted to make room") {
  // Evicting a live entry is how an attacker clears its own lockout: keep
  // failing from fresh addresses until the table rolls over.
  core::FailureLockout l;
  for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(1000, 7, 7);
  CHECK(l.locked(1000, 7, 7));
  for (std::uint32_t i = 0; i < 200; ++i) l.note(1001, 200 + i, 200 + i);
  CHECK(l.locked(1002, 7, 7));
}

TEST_CASE("the lockout runs out") {
  core::FailureLockout l;
  for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(1000, 7, 7);
  CHECK(l.locked(1000, 7, 7));
  CHECK_FALSE(l.locked(1000 + core::kLockoutMs + 1, 7, 7));
}

TEST_CASE("a good sign-in clears that address") {
  core::FailureLockout l;
  l.note(1000, 7, 7);
  l.clear(7, 7);
  for (int i = 0; i < core::kAuthFailLimit - 1; ++i) l.note(1000, 7, 7);
  CHECK_FALSE(l.locked(1000, 7, 7));
}

TEST_CASE("one neighbour's typing does not lock the whole network out") {
  // On a home LAN every host shares the on-link /64, so punishing a prefix at
  // the same threshold as an address means one person fat-fingering the token
  // five times locks out the household. The prefix must take noticeably more.
  core::FailureLockout l;
  const std::uint32_t lan = 7;
  for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(1000, lan, 100);
  CHECK(l.locked(1000, lan, 100));          // that phone, yes
  CHECK_FALSE(l.locked(1000, lan, 101));    // the one next to it, no
  // Keep going from fresh addresses in the same /64 and the prefix does trip.
  for (std::uint32_t a = 0; a < 40; ++a) {
    for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(1000, lan, 200 + a);
  }
  CHECK(l.locked(1000, lan, 999));
}

TEST_CASE("a phone the home already knows is judged on its own address only") {
  // The prefix and global counts exist to slow down somebody guessing a
  // secret. A device that has already proved it holds an allowed key is not
  // guessing, so shutting it out because of its neighbours — or because of a
  // flood anywhere on the internet — only denies the household its own hub.
  core::FailureLockout l;
  const std::uint32_t lan = 7;
  for (std::uint32_t a = 0; a < 40; ++a) {
    for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(1000, lan, 200 + a);
  }
  CHECK(l.locked(1000, lan, 999));                     // a stranger there
  CHECK_FALSE(l.locked(1000, lan, 999, /*known=*/true));  // the household's own
}

TEST_CASE("a known phone's own address still counts against it") {
  // The exemption is from its neighbours and from the world, not from itself.
  core::FailureLockout l;
  for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(1000, 7, 100);
  CHECK(l.locked(1000, 7, 100, /*known=*/true));
}

TEST_CASE("the clock rolling over does not unlock or re-lock anybody") {
  // Milliseconds are 32 bits and wrap after 49.7 days of uptime. Comparing
  // now >= until fails open across the wrap, and a stale row can come back to
  // life as live. Elapsed time has to be measured by unsigned subtraction.
  core::FailureLockout l;
  const std::uint32_t late = 0xFFFFFF00u;  // just before the wrap
  for (int i = 0; i < core::kAuthFailLimit; ++i) l.note(late, 7, 7);
  CHECK(l.locked(late + 10, 7, 7));            // still inside the window
  CHECK_FALSE(l.locked(late + core::kLockoutMs + 1, 7, 7));  // and it runs out
}
