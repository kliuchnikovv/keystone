// What a Matter controller may read about a bridged device — the identity the
// bridge publishes for every entity it mirrors.
//
// The Bridged Device Basic Information cluster (0x0039) is where the controller
// looks for a bridged device's name and for proof that it is the same device it
// saw before. Apple Home needs the second one: a controller that cannot match a
// device treats it as new, drops the old accessory record (with the room and the
// automations in it) and creates a fresh one in the Default Room.
//
// So the bridge publishes:
//   * `UniqueID` — a string derived from the hub's own address of the entity
//     (the chip that owns it + the entity id), which never changes;
//   * `NodeLabel` — the name a person gave the device in the hub;
//   * `ProductName` — what the device is, so the controller's device list reads
//     like a list of devices.
//
// Pure and host-tested: the firmware only puts the strings into the cluster.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/app_protocol.hpp"
#include "core/utf8_name.hpp"
#include "hubproto/payload.hpp"

namespace core::matter {

// The maximum length of the Bridged Device Basic Information `NodeLabel`
// (the Matter cluster allows 32 characters).
inline constexpr std::size_t kNodeLabelMax = 32;
// `UniqueID` allows 32 characters too.
inline constexpr std::size_t kUniqueIdMax = 32;
// `ProductName` allows 32 characters.
inline constexpr std::size_t kProductNameMax = 32;

// The stable identity of a bridged entity: "<chip>:<entity>", both in hex —
// "1:0100", "3:0300". It is derived from the hub's own addressing, so it
// survives a bridge restart, a re-pair and a change of the endpoint id.
//
// An entity can mirror to two Matter endpoints (temperature + humidity). The main
// one keeps the old string so an existing accessory is not dropped; the extra one
// gets ":h" appended. `channel` is the core::matter::Channel value; keeping it a
// plain integer here avoids coupling the identity helpers to the endpoint plan.
//
// Returns the number of characters written (not counting the terminating NUL).
inline std::size_t unique_id_for(std::uint8_t chip_id, std::uint16_t entity_id, char* out,
                                 std::size_t cap, std::uint8_t channel = 0) noexcept {
  static const char kHex[] = "0123456789abcdef";
  if (out == nullptr || cap < 9) return 0;  // "f:ffff:h" plus the NUL
  std::size_t w = 0;
  // The chip id: one hex digit (a chip id is 0..0x0A).
  out[w++] = kHex[chip_id & 0x0F];
  out[w++] = ':';
  // The entity id: always four hex digits, so "1:0100" and "3:0300" — the high
  // byte is the owner chip, the low byte the entity number.
  for (int shift = 12; shift >= 0; shift -= 4) {
    out[w++] = kHex[(entity_id >> shift) & 0x0F];
  }
  if (channel != 0) {
    out[w++] = ':';
    out[w++] = 'h';
  }
  out[w] = '\0';
  return w;
}

// The name a person gave the device, cut at a character boundary (see
// core/utf8_name.hpp). Matter's `NodeLabel` allows 32 characters and the hub's
// names are up to 31, so it fits.
inline std::size_t node_label_for(const char* name, char* out, std::size_t cap) noexcept {
  return copy_utf8_truncated(name, out, cap);
}

// What the device is called in the controller's device list: the hub's device
// type as a word ("light", "sensor", ...). The hub's type names are the same
// ones the console prints.
inline const char* product_name_for(std::uint8_t device_type) noexcept {
  return core::app::device_name(static_cast<hubproto::DeviceType>(device_type));
}

// The same, but from the *Matter* device type of the endpoint (what the plan
// holds). The hub's own device type is not persisted with the endpoint, and
// the Matter type says just as much to a person reading the controller's
// device list: "on/off light", "dimmable light", "occupancy sensor"...
inline const char* product_name_for_kind(std::uint16_t matter_kind) noexcept {
  switch (matter_kind) {
    case 0x0100: return "on/off light";
    case 0x0101: return "dimmable light";
    case 0x010C: return "color temperature light";
    case 0x010D: return "extended color light";
    case 0x010A: return "plug-in unit";
    case 0x0106: return "light sensor";
    case 0x0107: return "occupancy sensor";
    case 0x0015: return "contact sensor";
    case 0x0301: return "thermostat";
    case 0x0302: return "temperature sensor";
    case 0x0307: return "humidity sensor";
    case 0x000F: return "switch";
    default: return nullptr;
  }
}

}  // namespace core::matter
