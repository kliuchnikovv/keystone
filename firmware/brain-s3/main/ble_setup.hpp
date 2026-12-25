// BLE-side of first-time setup (docs/ble-onboarding.md).
//
// NimBLE is linked in (sdkconfig defaults), but its host stack is only brought
// up by ble_setup::start() when the hub enters setup mode, and torn down by
// ble_setup::stop() when it leaves. So the usual runtime pays nothing for BLE.
//
// Characteristics:
//   info       (...0002) READ            HubInfo JSON
//   wifi_scan  (...0003) WRITE + NOTIFY  {"op":"scan"} -> streamed network frames
//   apply      (...0004) WRITE + NOTIFY  {"ssid","password","token"} -> joining/ok/failed
//   abort      (...0005) WRITE           empty or {"op":"abort"}
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/ble_onboarding.hpp"

namespace ble_setup {

struct Callbacks {
  /** Called from poll() on the main loop to populate Wi-Fi scan results.
   *  Returns the number of networks written into `out` (<= cap). */
  std::size_t (*on_scan)(core::app::ble::Network* out, std::size_t cap) = nullptr;
  /** Called from poll() on the main loop when a valid `apply` request arrives.
   *  When `keep_wifi` is true, `ssid`/`password` are empty and the hub keeps its current Wi-Fi. */
  void (*on_apply)(const char* ssid, const char* password, const char* token, bool keep_wifi) = nullptr;
  /** Called from poll() on the main loop when `abort` arrives. */
  void (*on_abort)() = nullptr;
  /** Called from poll() on the main loop after the central went away, so a request it
   *  abandoned does not look like a second phone to the one that comes next. */
  void (*on_disconnect)() = nullptr;
};

/** Fingerprint (SHA-256 of the TLS cert, "AA:BB:...") or nullptr if the firmware has
 *  no TLS identity. Passed in because the brain already computes it elsewhere. */
void set_fingerprint(const char* fp);

/** Advertising name and GATT device name. Copied internally. */
// The hub's Noise channel key as 64 hex characters, or nullptr for none.
// Bluetooth is one of the two places a phone first meets a hub, and in IK it
// cannot start a handshake without this key.
void set_hub_key(const char* hex);

void set_hub_name(const char* name);

/** Optional STA MAC ("AA:BB:CC:DD:EE:FF"), firmware version, and current Wi-Fi SSID for HubInfo. */
void set_mac(const char* mac);
void set_fw_version(const char* fw);
void set_wifi_ssid(const char* ssid);

/** Wire callbacks before calling start(). */
void set_callbacks(const Callbacks& cb);

/** Identifies the connection that wrote the pending `apply`; 0 when there is none. Counts up
 *  per connection and is never reused, unlike the stack's handles — the caller binds its
 *  confirmation to this, so a press at the hub answers one phone's request and no other. */
std::uint32_t apply_gen();

/** Whether that same connection is still up and encrypted with a full-length key. */
bool conn_live(std::uint32_t gen);

/** Push an `apply` status notification to the central that asked (best-effort). A status
 *  carrying a token is withheld unless that link is still up and encrypted. */
void notify_apply_status(core::app::ble::ApplyStage stage,
                         const char* ip_or_null,
                         const char* name_or_null,
                         const char* error_or_null,
                         const char* token_or_null = nullptr);

/** Process queued wifi_scan / apply / abort requests from the main loop (never
 *  blocks the NimBLE host task). */
void poll();

/** Bring NimBLE up, start advertising, register the GATT server. Idempotent. */
bool start();

/** Stop advertising, tear NimBLE down. Idempotent. */
void stop();

/** Is the stack currently running? */
bool running() noexcept;

}  // namespace ble_setup
