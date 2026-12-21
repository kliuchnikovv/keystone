#pragma once

// The server image's view of the Matter devices this hub itself commissioned.
//
// The commissioner image (the other OTA slot) is the one that opens a CASE
// session to each device and subscribes to its clusters — but only while it
// runs. The server image swaps back in after the commissioning finishes, and
// the pseudo-chip (0x03) that identifies those devices to the brain goes
// silent as soon as the commissioner's last heartbeat ages out (20 s). The
// hub's app then shows every commissioned Matter device as "offline".
//
// This module keeps the pseudo-chip alive in the server image: it reads the
// node table the commissioner persisted (NVS namespace "matter", keys
// "nodes" / "ents" / "addrs"), announces chip 0x03 with the same boot id,
// re-declares each saved entity and sends a heartbeat every 5 seconds. The
// brain sees a live chip and the app shows the devices online.
//
// The *values* are a separate job: the commissioner image subscribed to a
// device while it commissioned it, and then swapped back here — taking the
// subscription with it. The devices were in the app, but their readings were
// stuck at whatever they were when the commissioning ended ("0" instead of
// the temperature). matter_subscription.cpp subscribes again, by the
// operational address the commissioner saved, and turns the reports into
// STATE.

#include <cstdint>

namespace core {
class Bus;
}

namespace matter_subscriber {

// Load the saved Matter devices, announce chip 0x03, start the heartbeat task
// and subscribe to the saved nodes (so their values are live, not frozen at
// the commissioning). A no-op if NVS has no Matter devices (the commissioner
// never ran).
void start(core::Bus* bus);

// Re-publish HELLO + every DECLARE + DeclareEnd + heartbeat. Called by the
// server image's QUERY handler when the brain asks for chip 0x03.
void on_query();

// Remove a commissioned Matter device (the app's "Remove device" / console `unpair`):
// clears the node from NVS, stops its subscription and sends UNDECLARE for every
// entity of that node so the brain and the Matter bridge drop it immediately.
bool unpair(std::uint16_t entity_id);

// Make a commissioned Matter device identify itself (blink) from the server image.
bool identify(std::uint16_t entity_id, std::uint16_t seconds);

}  // namespace matter_subscriber
