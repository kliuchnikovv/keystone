// "A person at the hub said yes to THIS pairing."
//
// A pairing over Bluetooth may be handed the token that unlocks the home; on a hub that has
// no token yet, whoever pairs first owns it from then on. Bluetooth itself cannot say who is
// asking — anyone in range can open a link — so the hub asks for a short press on its own
// button and acts only when that press answers the request that was already waiting.
//
// Three rules, and each one is a hole somebody could otherwise walk through:
//   - the press must come AFTER the request. A press that came first authorises nothing, or
//     someone in range could wait for the owner to press the button for their own phone and
//     take the token with a request sent a moment sooner.
//   - the press answers ONE request, for ONE connection. Connections are identified by a
//     number the caller never reuses — the stack's own handles are reused, so a peer that
//     reconnects, or a different one taking the freed slot, would otherwise match.
//   - two requests at once are both refused. A person at the hub cannot tell which phone
//     their press would answer. An attacker can make pairing fail; they must not be able to
//     make it approve them.
//   - a request whose phone goes away poisons the window. The person was told to press the
//     button and is walking to the hub; their phone dropping must not let somebody else take
//     that request's place, because the press they are about to make was meant for it.
//     Ordering cannot catch that one: the intruder's request really does arrive first.
//     So nothing is approved until the interrupted request would have expired anyway, and
//     the phone is told to wait rather than to press a button that would refuse it.
//
// Times are milliseconds from the caller's clock and may wrap; comparisons carry the wrap.
// Whether the link is still up and encrypted is the caller's to check — that needs the radio.
#pragma once

#include <cstdint>

namespace core {

class BleConfirm {
 public:
  enum class Pend {
    Waiting,   // held; the person at the hub is being asked to press the button
    Conflict,     // another phone was already waiting: both are refused
    Interrupted,  // a pairing was interrupted; nothing can be approved until that settles
  };

  explicit BleConfirm(std::uint32_t window_ms) noexcept : window_(window_ms) {}

  /** A short press on the hub's button. */
  void tap(std::uint32_t now) noexcept { tap_at_ = stamp(now); }

  /** Hold a request and ask for the press. */
  Pend pend(std::uint32_t now, std::uint32_t gen) noexcept {
    if (abandoned_at_ != 0 && now - abandoned_at_ <= window_) {
      tap_at_ = 0;
      return Pend::Interrupted;
    }
    const bool other_waiting = waiting(now) && gen_ != gen;
    tap_at_ = 0;  // a press made before this request is not an answer to it
    if (other_waiting) {
      at_ = 0;
      return Pend::Conflict;
    }
    gen_ = gen;
    at_ = stamp(now);
    return Pend::Waiting;
  }

  /** Whether this request is the one a person at the hub answered. Spends the answer. */
  bool take(std::uint32_t now, std::uint32_t gen) noexcept {
    if (abandoned_at_ != 0 && now - abandoned_at_ <= window_) return false;
    if (gen == 0 || !waiting(now) || gen_ != gen) return false;
    if (tap_at_ == 0 || now - tap_at_ > window_) return false;       // nobody pressed, or long ago
    if (static_cast<std::int32_t>(tap_at_ - at_) < 0) return false;  // the press came first
    at_ = 0;
    tap_at_ = 0;
    return true;
  }

  /** The phone that asked is gone; its request goes with it. */
  /** The phone that asked has gone away. Its request goes with it, and nothing is approved
   *  until it would have expired: the press it asked for may still be on its way. */
  void abandon(std::uint32_t now) noexcept {
    if (at_ == 0) return;  // nothing was waiting; a central that just left is not an interruption
    at_ = 0;
    gen_ = 0;
    tap_at_ = 0;
    abandoned_at_ = stamp(now);
  }

 private:
  // 0 means "never", so a real timestamp of 0 is nudged by a millisecond.
  static std::uint32_t stamp(std::uint32_t now) noexcept { return now == 0 ? 1 : now; }
  bool waiting(std::uint32_t now) const noexcept { return at_ != 0 && now - at_ <= window_; }

  std::uint32_t window_;
  std::uint32_t at_ = 0;      // when the held request arrived, 0 = none
  std::uint32_t tap_at_ = 0;  // when the button was pressed, 0 = not pressed
  std::uint32_t gen_ = 0;     // which connection the held request belongs to
  std::uint32_t abandoned_at_ = 0;  // when a held request lost its phone, 0 = none
};

}  // namespace core
