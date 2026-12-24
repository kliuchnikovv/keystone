// ChipResetPolicy: automatic and manual hardware-reset policy for co-processors
// that have a physical EN/RST line wired from the brain.
//
// Portable C++17, zero ESP-IDF/GPIO dependencies (SPEC Invariant 3). The brain
// injects a ResetFn callback that actually pulses the reset pin, plus an
// optional GuardFn (e.g. "is OTA currently running for this chip?") so a chip
// is never reset mid-flash.
//
// Behaviour per registered chip:
//   - Alive (seen && !silent): clears consecutive failure counters and gave_up.
//   - Silent (seen && silent): after `first_reset_after_ms` since last_rx_ms,
//     triggers a hardware reset. If the chip still does not speak, retries with
//     exponential backoff (`backoff_ms[]`) up to `max_consecutive_resets`, then
//     stops auto-resetting and emits Event::GaveUp (so a dead/unplugged board
//     is not hammered forever).
//   - Never seen since brain boot: after `startup_grace_ms` from the first
//     poll, treats the chip as wedged before the brain booted and applies the
//     same reset/backoff sequence.
//   - Manual reset: always allowed for registered chips unless blocked by
//     GuardFn; clears gave_up so auto-recovery can resume if needed.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/chip_monitor.hpp"

namespace core {

class ChipResetPolicy {
 public:
  static constexpr std::size_t kMaxChips = ChipMonitor::kMaxChips;
  static constexpr std::size_t kBackoffSteps = 4;

  struct Config {
    // Wait this long after the last received frame before the first auto-reset.
    // ChipMonitor marks a chip Lost at 20 s and probes with QUERY at 30 s, so
    // 40 s gives the chip one QUERY round-trip to recover on its own first.
    std::uint32_t first_reset_after_ms = 40000;

    // Wait this long after brain boot before resetting a registered chip that
    // has never sent a single frame (e.g. it was already wedged before S3 booted).
    std::uint32_t startup_grace_ms = 45000;

    // Delays between subsequent auto-reset attempts if the chip stays silent.
    std::uint32_t backoff_ms[kBackoffSteps] = {60000, 180000, 600000, 1800000};

    // Stop auto-resetting after this many consecutive resets without any
    // inbound frame (0 = unlimited).
    unsigned max_consecutive_resets = 5;
  };

  enum class Event : std::uint8_t {
    AutoReset = 0,    // value = consecutive attempt number (1..N)
    ManualReset = 1,  // value = total resets triggered for this chip
    GaveUp = 2,       // value = consecutive attempts before giving up
  };

  // Returns true if the reset pulse was started, false if busy/unavailable.
  using ResetFn = bool (*)(void* ctx, std::uint8_t chip_id);
  // Returns true if resetting `chip_id` is currently allowed (e.g. no OTA).
  using GuardFn = bool (*)(void* ctx, std::uint8_t chip_id);
  using EventFn = void (*)(void* ctx, std::uint8_t chip_id, Event ev, std::uint32_t value);

  struct Stats {
    bool          registered = false;
    bool          gave_up = false;
    std::uint32_t total_resets = 0;
    unsigned      consecutive_resets = 0;
    std::uint32_t last_reset_ms = 0;
  };

  // Non-trivial default constructor so placing an instance in a zero-initialized
  // BSS section (e.g. EXT_RAM_BSS_ATTR on ESP32) still runs runtime init for cfg_.
  ChipResetPolicy() noexcept : cfg_(Config{}) {}
  explicit ChipResetPolicy(Config cfg) noexcept : cfg_(cfg) {}

  void set_reset(ResetFn fn, void* ctx) noexcept { reset_fn_ = fn; reset_ctx_ = ctx; }
  void set_guard(GuardFn fn, void* ctx) noexcept { guard_fn_ = fn; guard_ctx_ = ctx; }
  void on_event(EventFn fn, void* ctx) noexcept { ev_fn_ = fn; ev_ctx_ = ctx; }

  // Mark `chip_id` as having a physical reset line managed by this policy.
  void register_chip(std::uint8_t chip_id) noexcept {
    if (chip_id == 0 || chip_id >= kMaxChips) return;
    chips_[chip_id].registered = true;
  }

  const Stats* stats(std::uint8_t chip_id) const noexcept {
    if (chip_id == 0 || chip_id >= kMaxChips || !chips_[chip_id].registered) return nullptr;
    return &chips_[chip_id];
  }

  // Trigger a manual reset (from console or app). Refuses unregistered chips
  // and chips currently blocked by GuardFn (e.g. mid-OTA).
  bool trigger_manual(std::uint8_t chip_id, std::uint32_t now_ms) noexcept {
    if (chip_id == 0 || chip_id >= kMaxChips) return false;
    Stats& s = chips_[chip_id];
    if (!s.registered || reset_fn_ == nullptr) return false;
    if (guard_fn_ != nullptr && !guard_fn_(guard_ctx_, chip_id)) return false;
    if (!reset_fn_(reset_ctx_, chip_id)) return false;
    s.gave_up = false;
    s.last_reset_ms = now_ms;
    ++s.total_resets;
    // Count toward backoff spacing so poll() does not immediately auto-reset
    // right after a manual reset.
    if (s.consecutive_resets == 0) s.consecutive_resets = 1;
    emit(chip_id, Event::ManualReset, s.total_resets);
    return true;
  }

  // Drive from the main loop (right after ChipMonitor::poll).
  void poll(const ChipMonitor& monitor, std::uint32_t now_ms) noexcept {
    if (!started_) {
      started_ = true;
      boot_ms_ = now_ms;
    }
    if (reset_fn_ == nullptr) return;

    for (std::size_t id = 1; id < kMaxChips; ++id) {
      Stats& s = chips_[id];
      if (!s.registered) continue;

      const auto chip_id = static_cast<std::uint8_t>(id);
      const ChipMonitor::Info* ci = monitor.info(chip_id);

      // Healthy chip: clear failure state.
      if (ci != nullptr && !ci->silent) {
        s.consecutive_resets = 0;
        s.gave_up = false;
        continue;
      }

      if (s.gave_up) continue;
      if (guard_fn_ != nullptr && !guard_fn_(guard_ctx_, chip_id)) continue;

      bool due = false;
      if (s.consecutive_resets == 0) {
        if (ci == nullptr) {
          due = static_cast<std::uint32_t>(now_ms - boot_ms_) >= cfg_.startup_grace_ms;
        } else {
          due = static_cast<std::uint32_t>(now_ms - ci->last_rx_ms) >= cfg_.first_reset_after_ms;
        }
      } else {
        const std::size_t idx =
            (s.consecutive_resets - 1 < kBackoffSteps) ? (s.consecutive_resets - 1) : (kBackoffSteps - 1);
        const std::uint32_t wait_ms = cfg_.backoff_ms[idx];
        due = static_cast<std::uint32_t>(now_ms - s.last_reset_ms) >= wait_ms;
      }

      if (!due) continue;

      if (cfg_.max_consecutive_resets > 0 && s.consecutive_resets >= cfg_.max_consecutive_resets) {
        s.gave_up = true;
        emit(chip_id, Event::GaveUp, static_cast<std::uint32_t>(s.consecutive_resets));
        continue;
      }

      if (reset_fn_(reset_ctx_, chip_id)) {
        ++s.consecutive_resets;
        ++s.total_resets;
        s.last_reset_ms = now_ms;
        emit(chip_id, Event::AutoReset, static_cast<std::uint32_t>(s.consecutive_resets));
      }
    }
  }

 private:
  void emit(std::uint8_t chip_id, Event ev, std::uint32_t value) noexcept {
    if (ev_fn_ != nullptr) ev_fn_(ev_ctx_, chip_id, ev, value);
  }

  Config cfg_{};
  bool started_ = false;
  std::uint32_t boot_ms_ = 0;
  Stats chips_[kMaxChips] = {};
  ResetFn reset_fn_ = nullptr;
  void* reset_ctx_ = nullptr;
  GuardFn guard_fn_ = nullptr;
  void* guard_ctx_ = nullptr;
  EventFn ev_fn_ = nullptr;
  void* ev_ctx_ = nullptr;
};

}  // namespace core
