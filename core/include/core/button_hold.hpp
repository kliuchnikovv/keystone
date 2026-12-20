// A tiny state machine for "hold the button for N ms → fire once".
//
// The brain-s3 polls GPIO0 (the BOOT button) at a fixed rate and asks this class whether the
// current tick should fire. It handles three things worth testing without hardware:
//   - debounce (ignore the first few ticks after an edge),
//   - the "hold for N ms" threshold,
//   - re-arming: after one fire, the button must be released before another hold can fire.
//
// Everything is in ticks, not milliseconds — the caller decides the rate. For ~5 s at 20 Hz
// (every 50 ms), pass hold_ticks=100, debounce_ticks=2.
#pragma once

#include <cstdint>

namespace core {

class ButtonHold {
 public:
  ButtonHold(std::uint32_t hold_ticks, std::uint32_t debounce_ticks = 2) noexcept
      : hold_(hold_ticks), debounce_(debounce_ticks) {}

  /** `pressed` is the current debounced reading passed in by the caller every tick.
   *  Returns true exactly once per hold that crosses the threshold; the caller then does
   *  whatever "fire" means (open setup mode, in our case). */
  bool tick(bool pressed) noexcept {
    // Edge: changed reading starts a debounce counter.
    if (pressed != raw_) {
      raw_ = pressed;
      debounce_count_ = 0;
      return false;
    }
    if (debounce_count_ < debounce_) {
      ++debounce_count_;
      return false;
    }
    // Reading stable. Reflect it into the committed state.
    if (pressed) {
      if (!committed_pressed_) {
        committed_pressed_ = true;
        held_ = 1;
        return false;
      }
      if (fired_) return false;
      if (held_ >= hold_) {
        fired_ = true;
        return true;
      }
      ++held_;
      return false;
    }
    // Released and stable: re-arm for the next hold.
    committed_pressed_ = false;
    held_ = 0;
    fired_ = false;
    return false;
  }

  /** Reset to idle — e.g. the caller just handled a fire via a different path. */
  void reset() noexcept {
    raw_ = false;
    committed_pressed_ = false;
    debounce_count_ = 0;
    held_ = 0;
    fired_ = false;
  }

  std::uint32_t held_ticks() const noexcept { return held_; }
  bool is_pressed() const noexcept { return committed_pressed_; }
  bool has_fired() const noexcept { return fired_; }

 private:
  std::uint32_t hold_;
  std::uint32_t debounce_;
  bool raw_ = false;
  bool committed_pressed_ = false;
  std::uint32_t debounce_count_ = 0;
  std::uint32_t held_ = 0;
  bool fired_ = false;
};

}  // namespace core
