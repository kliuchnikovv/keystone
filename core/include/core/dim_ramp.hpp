// DimRamp: brightness steps while a button is held.
//
// A dimmer's "hold" is a Zigbee move command: the remote says "start going up" and, when the
// finger lifts, "stop". The hub turns that into a series of brightness commands, because a
// bridged device is driven one level at a time — there is no "move" on our wire.
//
// Two things the step math must respect (SPEC §6.1): brightness is 1..254, and 0 is not a
// brightness — a lamp at 0 is off, and a dim-down that reaches 0 would switch the light off
// instead of leaving it dim. So a ramp down stops at 1.
//
// The ramp is driven by its caller: `tick` says when a command is due and what level to send,
// and the brain's main loop sends it. Time is injected; there is no clock in here.
//
// A release can be lost — a sleepy remote, a dropped frame, a flat battery mid-hold — and a ramp
// nobody stops would walk the lamp to one end and sit there with the hub talking to itself. So a
// ramp also ends on its own after kSafetyMs.
#pragma once

#include <cstdint>

namespace core {

class DimRamp {
 public:
  static constexpr std::uint32_t kStepMs = 250;     // four steps a second: smooth, and cheap on air
  static constexpr std::uint8_t kStep = 25;         // of 254, about 10 % a step
  static constexpr std::uint8_t kFloor = 1;         // 0 is off, not dim
  static constexpr std::uint8_t kCeiling = 254;
  static constexpr std::uint32_t kSafetyMs = 5000;  // a lost Release must not ramp forever

  struct Step {
    bool send = false;
    std::uint8_t level = 0;
  };

  /** Begin ramping `entity` from the level it is at now. Starting again replaces any ramp in
   *  flight — one finger, one ramp. */
  void start(std::uint16_t entity, bool up, std::uint8_t from, std::uint32_t now_ms) noexcept {
    entity_ = entity;
    up_ = up;
    level_ = from < kFloor ? kFloor : from;
    next_ms_ = now_ms + kStepMs;
    give_up_ms_ = now_ms + kSafetyMs;
    running_ = true;
  }

  /** The finger lifted (or the caller gave up). */
  void stop() noexcept {
    running_ = false;
    entity_ = 0;
  }

  /** Call every loop. Says when a brightness command is due and what to send. */
  Step tick(std::uint32_t now_ms) noexcept {
    if (!running_) return Step{};
    if (now_ms >= give_up_ms_) {  // no release ever came
      stop();
      return Step{};
    }
    if (now_ms < next_ms_) return Step{};
    next_ms_ = now_ms + kStepMs;

    Step out;
    out.send = true;
    if (up_) {
      const unsigned raised = static_cast<unsigned>(level_) + kStep;
      if (raised >= kCeiling) {
        level_ = kCeiling;
        running_ = false;  // there is nowhere further to go; the stop that follows is harmless
      } else {
        level_ = static_cast<std::uint8_t>(raised);
      }
    } else {
      if (level_ <= kFloor + kStep) {
        level_ = kFloor;
        running_ = false;
      } else {
        level_ = static_cast<std::uint8_t>(level_ - kStep);
      }
    }
    out.level = level_;
    return out;
  }

  bool running() const noexcept { return running_; }

  /** The device being ramped, 0 when none is. */
  std::uint16_t entity() const noexcept { return running_ ? entity_ : 0; }

 private:
  std::uint16_t entity_ = 0;
  std::uint8_t level_ = 0;
  bool up_ = false;
  bool running_ = false;
  std::uint32_t next_ms_ = 0;
  std::uint32_t give_up_ms_ = 0;
};

}  // namespace core
