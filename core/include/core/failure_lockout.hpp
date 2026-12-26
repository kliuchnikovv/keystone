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

/** Failures from one /64 before that whole prefix is refused. Far above the
 *  per-address limit on purpose: on a home network every host shares the
 *  on-link /64, so at the same threshold one person mistyping the token five
 *  times would lock out the household. */
inline constexpr int kAuthFailPrefixLimit = 25;

/** Failures from all callers together inside one lockout window before the hub
 *  stops answering sign-in attempts at all. Generous next to the per-address
 *  limit, because tripping it inconveniences the household too — it is the
 *  backstop for an attacker with more prefixes than the table has rows. */
inline constexpr int kAuthFailGlobalLimit = 60;

class FailureLockout {
 public:
  /** True when this caller's sign-in attempts are not being answered.
   *
   * `known` says this exact address holds a live lease from a device the home
   * allows. Such a caller is not guessing a secret — it has already proved it
   * holds a key — so the prefix and global counts, which exist only to slow
   * guessing down, do not apply to it. Shutting it out because of its
   * neighbours, or because of a flood somewhere on the internet, would only
   * deny the household its own hub. Its OWN address still counts against it.
   *
   * The sealed path passes known as well: there is no secret to guess there,
   * the Noise handshake has already settled who is calling. */
  bool locked(std::uint32_t now_ms, std::uint32_t prefix, std::uint32_t addr,
              bool known = false) const noexcept {
    for (const auto& r : addrs_) {
      if (!r.used || r.key != addr) continue;
      if (r.fails >= kAuthFailLimit && live(now_ms, r)) return true;
      break;
    }
    if (known) return false;
    for (const auto& r : prefixes_) {
      if (!r.used || r.key != prefix) continue;
      if (r.fails >= kAuthFailPrefixLimit && live(now_ms, r)) return true;
      break;
    }
    return global_fails_ >= kAuthFailGlobalLimit && now_ms - global_at_ < kLockoutMs;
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
    bump(addrs_, now_ms, addr);
    bump(prefixes_, now_ms, prefix);
  }

  /** A sign-in that worked. Clears that caller's own count, and its prefix's:
   *  somebody in that network has the right secret, so the network is not a
   *  guessing attack. The global count stands — it is about everybody. */
  void clear(std::uint32_t prefix, std::uint32_t addr) noexcept {
    for (auto& r : addrs_) {
      if (r.used && r.key == addr) r = Row{};
    }
    for (auto& r : prefixes_) {
      if (r.used && r.key == prefix) r = Row{};
    }
  }

 private:
  struct Row {
    std::uint32_t key = 0;
    std::uint32_t at_ms = 0;  // the last failure, NOT a deadline: see live()
    int fails = 0;
    bool used = false;
  };

  // Milliseconds are 32 bits and wrap after 49.7 days of uptime. Comparing a
  // stored deadline with `now >= until` fails open across that wrap and can
  // bring a long-dead row back as live. Unsigned subtraction of two times is
  // correct across it, which is why rows store when they last failed.
  static bool live(std::uint32_t now_ms, const Row& r) noexcept {
    return now_ms - r.at_ms < kLockoutMs;
  }

  template <std::size_t N>
  void bump(Row (&table)[N], std::uint32_t now_ms, std::uint32_t key) noexcept {
    Row* row = nullptr;
    for (auto& r : table) {
      if (r.used && r.key == key) { row = &r; break; }
    }
    if (row == nullptr) {
      for (auto& r : table) {
        if (!r.used) { row = &r; break; }
      }
    }
    if (row == nullptr) {
      // Only a row whose window has run out may be reused. Evicting a live one
      // is how an attacker clears its own lockout: keep failing from fresh
      // addresses until the table rolls over. With none to spare, the global
      // count is what answers this caller.
      for (auto& r : table) {
        if (live(now_ms, r)) continue;
        if (row == nullptr || r.at_ms < row->at_ms) row = &r;
      }
      if (row == nullptr) return;
    }
    if (!row->used || row->key != key || !live(now_ms, *row)) *row = Row{};
    row->used = true;
    row->key = key;
    row->at_ms = now_ms;
    ++row->fails;
  }

  Row addrs_[8];
  Row prefixes_[4];
  std::uint32_t global_at_ = 0;
  int global_fails_ = 0;
};

}  // namespace core
