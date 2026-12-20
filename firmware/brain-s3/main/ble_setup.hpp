// BLE-side of first-time setup (docs/ble-onboarding.md).
//
// Stage 3a: NimBLE is linked in (sdkconfig defaults), but its host stack is only
// brought up by ble_setup::start() when the hub enters setup mode, and torn down by
// ble_setup::stop() when it leaves. So the usual runtime pays nothing for BLE.
//
// What stage 3a exposes: one primary service with a single `info` characteristic.
// A phone can scan, find the hub by its advertising name "Keystone-XXXX", connect,
// and read HubInfo as the JSON this file writes.
//
// Stage 3b adds the three other characteristics (wifi_scan, apply, abort) and wires
// them to the existing WSS setup pipeline (setup_token_request + wifi.set).
#pragma once

#include <cstddef>
#include <cstdint>

namespace ble_setup {

/** Fingerprint (SHA-256 of the TLS cert, "AA:BB:...") or nullptr if the firmware has
 *  no TLS identity. Passed in because the brain already computes it elsewhere. */
void set_fingerprint(const char* fp);

/** Advertising name and GATT device name. Copied internally. */
void set_hub_name(const char* name);

/** Bring NimBLE up, start advertising, register the GATT server. Idempotent. */
bool start();

/** Stop advertising, tear NimBLE down. Idempotent. */
void stop();

/** Is the stack currently running? */
bool running() noexcept;

}  // namespace ble_setup
