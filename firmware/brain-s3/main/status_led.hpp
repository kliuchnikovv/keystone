// Status LED on the brain's on-board WS2812. The GPIO is board-specific
// (CONFIG_KS_STATUS_LED_GPIO, defaults to 21 for the S3-Zero; 48 for
// ESP32-S3-DevKitC-1 v1.1 and WeAct Core S3 / N16R8 boards).
// Colour reflects hub health; updated from the main loop.
#pragma once

#include <cstdint>

namespace status_led {

enum class State : std::uint8_t {
  Booting,   // blue, steady
  Healthy,   // green, steady
  Degraded,  // amber/yellow, steady
  Offline,   // red, steady
  Setup,     // blue, slow pulse
  Pairing,   // green, slow pulse
  Off,       // user turned it off
};

void init();
void set(State s);
State current();
void tick(std::uint32_t now_ms);

// Debug override: while hold is true, set()/tick() store state but do not write
// the strip, so a diagnostic task can drive the LED directly via debug_rgb().
// Values are raw bytes 0-255; the normal `kMaxBrightness=12` cap does not apply.
void debug_hold(bool on);
void debug_rgb(std::uint8_t r, std::uint8_t g, std::uint8_t b);

}  // namespace status_led
