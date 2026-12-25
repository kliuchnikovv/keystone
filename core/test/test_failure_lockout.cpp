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
