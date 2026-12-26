// How much of the hub's processor a caller may spend before it says who it is.
//
// An IK responder does four X25519 operations — about 700 ms on this chip
// (design doc §5.4) — BEFORE it learns which device called, so an unwanted
// caller costs exactly as much as a welcome one. The bad-token lockout cannot
// help: it runs after a handshake that would never have happened.
//
// This lives in core, away from the sockets, because the arithmetic is the
// whole security property and the arithmetic is what got it wrong twice: a
// single hub-wide budget let anyone who could reach the port starve the
// household's own phones, and the per-address budget that replaced it reset a
// slot's count when the slot was reused — so an attacker with more addresses
// than slots had no per-address limit at all.
#pragma once

#include <cstddef>
#include <cstdint>

namespace core {

inline constexpr std::uint32_t kHandshakeWindowMs = 10000;

/** At most this many handshakes in a window, from everybody together.
 *
 * Five, because one costs ~700 ms: five already spends 3.5 s of a 10 s window
 * on callers the hub cannot yet identify. A bigger number is not a bigger
 * allowance, it is the hub doing nothing else. */
inline constexpr int kHandshakesTotal = 5;

/** And at most this many from one address, so one caller cannot take it all. */
inline constexpr int kHandshakesPerPeer = 2;

/** Of the total, this many are kept for addresses that have already completed a
 *  handshake with a key this home allows — so a flood of strangers cannot shut
 *  the household out of its own home. */
inline constexpr int kHandshakesReserved = 2;

/** How many addresses are tracked apart. Beyond this, callers share a bucket
 *  rather than being handed a fresh allowance each. */
inline constexpr std::size_t kHandshakePeerSlots = 6;

class HandshakeBudget {
 public:
  /** True when this caller may spend a handshake now, and charges it.
   *
   * `ip` is the caller's address, 0 when the server cannot see one (every such
   * caller shares one bucket: a limit per unknown address is no limit).
   * `known` says this address recently completed a handshake with an allowed
   * key — that is what the reserve is for. It is deliberately about the
   * ADDRESS, not the key: at this point in the handshake no key is known yet. */
  bool allow(std::uint32_t now_ms, std::uint32_t ip, bool known) noexcept {
    if (now_ms - window_ms_ >= kHandshakeWindowMs) {
      window_ms_ = now_ms;
      used_ = 0;
    }
    const int ceiling = known ? kHandshakesTotal : kHandshakesTotal - kHandshakesReserved;
    if (used_ >= ceiling) return false;

    Peer* slot = find(ip);
    if (slot == nullptr) {
      slot = take_slot(now_ms, ip, known);
      // No slot could be freed. For a stranger, refusing IS the point: reusing
      // a live slot is what let an attacker with many addresses refill, so
      // there is nothing to reuse. A known caller is never refused for this —
      // see take_slot: the slots and the window expire on different clocks, so
      // a flood across a window boundary can hold every slot at once, and the
      // household would be shut out of its own hub by a table, not a budget.
      if (slot == nullptr) return false;
    }
    if (now_ms - slot->window_ms >= kHandshakeWindowMs) {
      slot->window_ms = now_ms;
      slot->used = 0;
    }
    if (slot->used >= kHandshakesPerPeer) return false;
    ++slot->used;
    ++used_;
    return true;
  }

 private:
  struct Peer {
    std::uint32_t ip = 0;
    std::uint32_t window_ms = 0;
    int used = 0;
    bool taken = false;
    bool known = false;  // this address has proved it holds an allowed key
  };

  Peer* find(std::uint32_t ip) noexcept {
    for (auto& p : peers_) {
      if (p.taken && p.ip == ip) return &p;
    }
    return nullptr;
  }

  // A free or expired slot goes to anybody. A known caller that finds none may
  // additionally take the slot of a stranger — the global ceiling still bounds
  // the total work, so this costs the hub nothing and keeps the table from
  // becoming a second, unintended limit on the people who live here. A
  // stranger never takes a live slot, known or not.
  Peer* take_slot(std::uint32_t now_ms, std::uint32_t ip, bool known) noexcept {
    for (auto& p : peers_) {
      if (p.taken && now_ms - p.window_ms < kHandshakeWindowMs) continue;
      return claim(p, now_ms, ip, known);
    }
    if (!known) return nullptr;
    for (auto& p : peers_) {
      if (p.known) continue;  // another household address: leave it alone
      return claim(p, now_ms, ip, known);
    }
    return nullptr;
  }

  Peer* claim(Peer& p, std::uint32_t now_ms, std::uint32_t ip, bool known) noexcept {
    p.ip = ip;
    p.window_ms = now_ms;
    p.used = 0;
    p.taken = true;
    p.known = known;
    return &p;
  }

  Peer peers_[kHandshakePeerSlots];
  std::uint32_t window_ms_ = 0;
  int used_ = 0;
};

}  // namespace core
