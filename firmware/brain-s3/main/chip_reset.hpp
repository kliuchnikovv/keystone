// ChipResetLines: non-blocking hardware EN/RST pulse driver for co-processors.
//
// Direct-wire mode (active_high = false, default):
//   Configures each S3 GPIO as open-drain (GPIO_MODE_OUTPUT_OD) with internal
//   pull-ups and pull-downs disabled. Idle level = 1 (high-Z), so the C6's own
//   pull-up holds RST high and pressing the physical reset button on the C6
//   never shorts the S3 pin. A reset drives the pin LOW for `pulse_ms` (100 ms
//   default, enough to discharge the DevKitC's 1 uF EN capacitor) and releases
//   it back to high-Z from a one-shot esp_timer.
//
// Transistor mode (active_high = true, if an external N-MOSFET / NPN is added):
//   Push-pull output, idle LOW, pulses HIGH to pull C6 RST to GND.
#pragma once

#include <cstddef>
#include <cstdint>

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace fw {

class ChipResetLines {
 public:
  static constexpr std::size_t kMaxLines = 4;
  static constexpr std::uint32_t kDefaultPulseMs = 100;

  ChipResetLines() noexcept = default;

  // Bind `chip_id` to `gpio` and immediately place the pin in its idle state.
  // Must be called once per chip during app_main before any pulse().
  esp_err_t add(std::uint8_t chip_id, gpio_num_t gpio, bool active_high = false) noexcept {
    if (count_ >= kMaxLines) return ESP_ERR_NO_MEM;
    Slot& s = slots_[count_];
    s.chip_id = chip_id;
    s.gpio = gpio;
    s.active_high = active_high;
    s.pulsing = false;

    const int idle_level = active_high ? 0 : 1;
    // Pre-load the output register before enabling output so there is no
    // low glitch on the C6 RST pin when the brain boots.
    gpio_set_level(gpio, idle_level);

    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << static_cast<unsigned>(gpio);
    cfg.mode = active_high ? GPIO_MODE_OUTPUT : GPIO_MODE_OUTPUT_OD;
    cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = active_high ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) return err;
    gpio_set_level(gpio, idle_level);

    esp_timer_create_args_t ta = {};
    ta.callback = &ChipResetLines::on_release;
    ta.arg = &s;
    ta.dispatch_method = ESP_TIMER_TASK;
    ta.name = "chip_rst";
    err = esp_timer_create(&ta, &s.timer);
    if (err != ESP_OK) return err;

    ++count_;
    return ESP_OK;
  }

  // Start a non-blocking reset pulse for `chip_id`. Returns false if the chip
  // is not registered or a pulse is already in progress.
  bool pulse(std::uint8_t chip_id, std::uint32_t pulse_ms = kDefaultPulseMs) noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      Slot& s = slots_[i];
      if (s.chip_id != chip_id) continue;
      if (s.pulsing || s.timer == nullptr) return false;
      s.pulsing = true;
      gpio_set_level(s.gpio, s.active_high ? 1 : 0);
      const esp_err_t err = esp_timer_start_once(
          s.timer, static_cast<std::uint64_t>(pulse_ms) * 1000ULL);
      if (err != ESP_OK) {
        gpio_set_level(s.gpio, s.active_high ? 0 : 1);
        s.pulsing = false;
        ESP_LOGE("chip_rst", "timer start failed for chip 0x%02x: %s",
                 static_cast<unsigned>(chip_id), esp_err_to_name(err));
        return false;
      }
      return true;
    }
    return false;
  }

  static bool pulse_thunk(void* ctx, std::uint8_t chip_id) noexcept {
    return static_cast<ChipResetLines*>(ctx)->pulse(chip_id);
  }

 private:
  struct Slot {
    std::uint8_t chip_id = 0;
    gpio_num_t gpio = GPIO_NUM_NC;
    bool active_high = false;
    volatile bool pulsing = false;
    esp_timer_handle_t timer = nullptr;
  };

  static void on_release(void* arg) noexcept {
    auto* s = static_cast<Slot*>(arg);
    gpio_set_level(s->gpio, s->active_high ? 0 : 1);
    s->pulsing = false;
  }

  Slot slots_[kMaxLines] = {};
  std::size_t count_ = 0;
};

}  // namespace fw
