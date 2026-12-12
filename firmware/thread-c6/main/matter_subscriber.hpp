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
// "nodes" / "ents"), announces chip 0x03 with the same boot id, re-declares
// each saved entity and sends a heartbeat every 5 seconds. The brain sees a
// live chip and the app shows the devices online — with the values the
// commissioner published at commissioning time (there is no CASE subscription
// here yet: that is the follow-up, docs/matter-backlog.md § "The server
// image's subscription path").

#include <cstdint>

namespace core {
class Bus;
}

namespace matter_subscriber {

// Load the saved Matter devices, announce chip 0x03 and start the heartbeat
// task. A no-op if NVS has no Matter devices (the commissioner never ran).
void start(core::Bus* bus);

// Re-publish HELLO + every DECLARE + DeclareEnd + heartbeat. Called by the
// server image's QUERY handler when the brain asks for chip 0x03.
void on_query();

}  // namespace matter_subscriber
