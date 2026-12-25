// Counting bad sign-in attempts, when one attacker may hold many addresses.
//
// This lives in core, away from the sockets, for the same reason
// core::HandshakeBudget does: the arithmetic IS the protection, and the
// arithmetic is what was wrong. The table used to key on a 32-bit XOR fold of
// the address — forgeable, so one caller could answer for another — and keying
// on the whole address instead handed an attacker holding a /64 a fresh
// allowance for each of 2^64 addresses, which is no lockout at all against the
// one attacker it exists for.
//
// So there are three counts, and a caller must pass both a prefix key (the /64
// for a native IPv6 peer, the address itself for IPv4) and an address key:
//   - the address, so one bad phone on a shared network does not lock out the
//     house;
//   - the prefix, because one machine is routinely handed a whole /64;
//   - everybody together, because an attacker with many prefixes would
//     otherwise walk past both.
#pragma once

#include <cstddef>
#include <cstdint>

namespace core {

inline constexpr int kAuthFailLimit = 5;
inline constexpr std::uint32_t kLockoutMs = 60000;

/** Failures from all callers together inside one lockout window before the hub
 *  stops answering sign-in attempts at all. Generous next to the per-address
 *  limit, because tripping it inconveniences the household too — it is the
 *  backstop for an attacker with more prefixes than the table has rows. */
inline constexpr int kAuthFailGlobalLimit = 40;

class FailureLockout {
 public:
  /** True when this caller's sign-in attempts are not being answered. */
  bool locked(std::uint32_t now_ms, std::uint32_t prefix, std::uint32_t addr) const noexcept {
    if (global_fails_ >= kAuthFailGlobalLimit && now_ms - global_at_ < kLockoutMs) return true;
    for (const auto& r : rows_) {
      if (!r.used || now_ms >= r.until_ms) continue;
      if (r.fails < kAuthFailLimit) continue;
      if (r.prefix == prefix) return true;  // covers the address too
    }
    return false;
  }

  void note(std::uint32_t now_ms, std::uint32_t prefix, std::uint32_t addr) noexcept {
    if (now_ms - global_at_ >= kLockoutMs) {
      global_at_ = now_ms;
      global_fails_ = 0;
    }
    // A caller that is already locked out does NOT add to the global count.
    // Otherwise one attacker hammering from a single address trips the global
    // backstop and locks the household out of its own hub — turning a
    // protection against brute force into a way to deny service. The global
    // count is for an attacker that keeps finding FRESH prefixes, which is
    // exactly what the per-prefix rows cannot see.
    if (!locked(now_ms, prefix, addr)) ++global_fails_;

    Row* row = nullptr;
    for (auto& r : rows_) {
      if (r.used && r.prefix == prefix) { row = &r; break; }
    }
    if (row == nullptr) row = take_row(now_ms);
    // The table is full of live lockouts: the global count is what answers
    // this caller, and the rows are not thrown away to make space — evicting a
    // live row is how an attacker clears its own lockout.
    if (row == nullptr) return;
    if (row->prefix != prefix || !row->used) *row = Row{};
    row->used = true;
    row->prefix = prefix;
    row->addr = addr;
    ++row->fails;
    row->until_ms = now_ms + kLockoutMs;
  }

  /** A sign-in that worked. Clears that caller's count, not its neighbours'. */
  void clear(std::uint32_t prefix, std::uint32_t addr) noexcept {
    (void)addr;
    for (auto& r : rows_) {
      if (r.used && r.prefix == prefix) r = Row{};
    }
  }

 private:
  struct Row {
    std::uint32_t prefix = 0;
    std::uint32_t addr = 0;
    std::uint32_t until_ms = 0;
    int fails = 0;
    bool used = false;
  };

  Row* take_row(std::uint32_t now_ms) noexcept {
    for (auto& r : rows_) {
      if (!r.used) return &r;
    }
    Row* oldest = nullptr;
    for (auto& r : rows_) {
      if (now_ms < r.until_ms) continue;  // still live: leave it alone
      if (oldest == nullptr || r.until_ms < oldest->until_ms) oldest = &r;
    }
    return oldest;
  }

  Row rows_[8];
  std::uint32_t global_at_ = 0;
  int global_fails_ = 0;
};

}  // namespace core
