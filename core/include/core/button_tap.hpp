// A tiny state machine for "a short press → fire once, on release".
//
// The BOOT button on the brain already opens setup mode when it is held for 5 s
// (core::ButtonHold). This is the other half: a *short* press, which the hub takes as a
// person standing at it saying yes — the physical confirmation a pairing needs before the
// hub will hand over the token that unlocks the home.
//
// Two things make it worth testing without hardware, and both are about not confirming
// something nobody meant to confirm:
//   - a long hold must NOT count as a tap, or opening setup mode would also confirm a
//     pairing request that happened to be waiting;
//   - contact bounce must not read as a press, or a knock on the desk could say yes.
//
// Everything is in ticks, not milliseconds — the caller decides the rate. For "shorter than
// 1.5 s" at 20 Hz (every 50 ms), pass max_ticks=30, debounce_ticks=2.
#pragma once

#include <cstdint>

namespace core {

class ButtonTap {
 public:
  explicit ButtonTap(std::uint32_t max_ticks, std::uint32_t debounce_ticks = 2) noexcept
      : max_(max_ticks), debounce_(debounce_ticks) {}

  /** `pressed` is the current reading, passed in every tick. Returns true exactly once per
   *  short press, on the tick the release becomes stable. */
  bool tick(bool pressed) noexcept {
    if (pressed != raw_) {
      raw_ = pressed;
      debounce_count_ = 0;
      return false;
    }
    if (debounce_count_ < debounce_) {
      ++debounce_count_;
      return false;
    }
    // The reading is stable.
    if (pressed) {
      if (!committed_pressed_) {
        committed_pressed_ = true;
        held_ = 1;
        too_long_ = false;
        return false;
      }
      ++held_;
      // Past the limit it is a hold, not a tap, and letting go later must not fire: a person
      // holding the button to open setup mode is not answering a question about pairing.
      if (held_ > max_) too_long_ = true;
      return false;
    }
    if (!committed_pressed_) return false;  // released without a committed press
    committed_pressed_ = false;
    const bool fire = !too_long_;
    held_ = 0;
    too_long_ = false;
    return fire;
  }

  void reset() noexcept {
    raw_ = false;
    committed_pressed_ = false;
    debounce_count_ = 0;
    held_ = 0;
    too_long_ = false;
  }

 private:
  std::uint32_t max_;
  std::uint32_t debounce_;
  bool raw_ = false;
  bool committed_pressed_ = false;
  std::uint32_t debounce_count_ = 0;
  std::uint32_t held_ = 0;
  bool too_long_ = false;
};

}  // namespace core
