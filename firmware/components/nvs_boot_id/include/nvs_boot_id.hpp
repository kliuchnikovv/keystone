// A persistent reboot counter in NVS (SPEC §4.2, Phase 5).
//
// Each call reads the stored boot_id, increments it (wrapping 0xFF -> 1, so the
// value stays in 1..255), persists it, and returns the new value. Call once at
// startup and put the result in every outgoing header's boot_id field; the brain
// uses a changed boot_id as its resync trigger.
//
// The counter counts *crashes*, not starts.
//
// The counter is what decides "this chip is in a crash loop, wipe its NVS" —
// and that decision is destructive, so it must not be triggered by ordinary
// restarts. Most restarts are not crashes: opening the USB port resets the
// chip (the USB-Serial/JTAG reports rst:0x15), an OTA slot swap reboots it, a
// power cycle reboots it. Fifty of those — a bench where the console is
// opened repeatedly, a USB hub that bounces — and the wipe fires on a chip
// that is working perfectly well, taking the Thread network and the Matter
// devices with it.
//
// So the counter only moves when the previous run ended in a crash: a panic, a
// watchdog, a CPU lockup, a brownout. Everything else resets it to 1, because
// a healthy start means the chip is not looping.
//
// `next_boot_id()` without the flag keeps the old behaviour (every start
// counts) — the brain-s3 uses it, and there the counter is a resync trigger
// rather than a wipe trigger.
#pragma once

#include <cstdint>

namespace fw {

// Returns the incremented, persisted boot_id. Returns 0 only if NVS is
// unavailable (caller may treat 0 as "unknown").
//
// `crashed` says whether the previous run ended in a crash. When it is false
// the counter is reset to 1 instead of being incremented: the chip started
// normally, so whatever came before was not a loop.
std::uint8_t next_boot_id(bool crashed = true) noexcept;

}  // namespace fw
