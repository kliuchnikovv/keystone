#pragma once

// The server image's live values for the Matter devices this hub commissioned.
//
// The commissioner image (the other OTA slot) is what opens a CASE session to
// a device and subscribes to its clusters — but only while it runs. When the
// commissioning finishes, the chip swaps back to the server image, and with it
// goes the subscription: the device stays in the app (the node table is in
// NVS, and matter_subscriber.cpp re-declares it) but its readings stop. The
// app then shows "0" where the temperature and the humidity should be.
//
// This module is the missing half: it subscribes to the saved nodes and turns
// the incoming reports into STATE frames on the hub bus. The subscription has
// to reach the device without DNS-SD: the server image's resolver answers in
// the LAN domain "local" (Apple Home needs it there), while a Thread device
// registers in ".default.service.arpa.". So the operational IPv6 the
// commissioner saw (saved in NVS, see core/matter_addr.hpp) is handed to CHIP
// as a *fallback* resolve result — CHIP tries DNS-SD first and falls back to
// that address when the lookup does not answer.
//
// One task owns every CHIP call and every publish into the bus: the reports
// arrive on CHIP's own task, and publishing from there would touch the bus
// under the CHIP stack lock. The values are handed over through a queue and
// published from this module's task, exactly as commissioner.cpp does it.

#include <cstddef>
#include <cstdint>

#include "core/matter_entity.hpp"

namespace core {
class Bus;
}

namespace matter_subscription {

// One entity of a node: the hub's entity id and the attributes it carries.
//
// The attribute list is core::matter::NodeAttr — the same shape the hub's
// Matter plan uses — so the report matching (core::matter::match_report) works
// on it directly, and the host tests cover the code that runs here.
using Entity = core::matter::EntityWithId;

// One commissioned node: its Matter node id, the entities it became, and the
// operational address the commissioner saw (`addr_used` says whether there is
// one — without it the node cannot be reached at all).
struct Node {
  std::uint64_t node_id = 0;
  std::uint8_t entity_count = 0;
  Entity entities[4] = {};
  bool addr_used = false;
  std::uint16_t addr_port = 0;
  std::uint8_t addr_ipv6[16] = {};
};

// Start the subscription worker and subscribe to every node in `nodes`.
// Returns the number of nodes the worker took on.
std::size_t start(core::Bus* bus, const Node* nodes, std::size_t count);

// Stop retrying and drop reports for a node that was removed (unpaired).
void remove_node(std::uint64_t node_id);

// Invoke the Identify command (blink) on a commissioned Matter node using the
// server image's CHIP controller and active fabric.
bool identify(std::uint64_t node_id, std::uint16_t endpoint, std::uint16_t seconds);

}  // namespace matter_subscription
