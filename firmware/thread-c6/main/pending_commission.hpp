// A one-item queue of a Matter commissioning payload that survives a reboot.
//
// The hub does not carry CHIP any more: the commissioner lives on a separate
// OTA slot of this chip (docs/commissioner-swap.md). To add a Matter device,
// the server image saves the payload the app handed over, switches to the
// commissioner slot and reboots; the commissioner image picks the payload up
// as its first order of business and runs the commissioning on it. NVS is the
// only storage that survives the reboot — RAM does not.
//
// The queue holds AT MOST one payload. A second put() replaces the first; a
// take() consumes it. The commissioner always drains the queue before it
// listens for a fresh MatterPair from the brain.
//
// Both images link this file — the server writes, the commissioner reads.
#pragma once

#include <cstddef>
#include <cstdint>

namespace pending_commission {

// Store `kind` + `bytes[0..len)` as the one pending payload. Returns false when
// the payload is empty, too big, or NVS refuses the write.
bool put(std::uint8_t kind, const std::uint8_t* bytes, std::size_t len);

// If a payload is queued, copy it into `out_bytes` (up to `cap` bytes), set
// `out_len` to its length and `out_kind` to its kind, remove it from NVS, and
// return true. Otherwise return false (no queued payload, or `cap` is too
// small — in that case the queued payload stays in NVS).
bool take(std::uint8_t& out_kind, std::uint8_t* out_bytes, std::size_t cap,
          std::size_t& out_len);

// Drop whatever is queued (if anything). Safe to call when the queue is empty.
void clear();

}  // namespace pending_commission
