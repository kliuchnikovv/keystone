// The operational (Thread) addresses of the Matter devices this hub has
// commissioned. The commissioner image writes them to NVS after the CASE
// session comes up; the server image reads them so it can open a session
// without going through DNS-SD (the server image's DNS-SD stack is the
// Border Router's, which answers in the LAN domain "local" for Apple Home —
// a Thread device lives in ".default.service.arpa." and is not there).
//
// The on-wire layout is explicit (no struct padding), so both images read
// the same bytes on every boot. See the commissioner's SavedNodes / SavedEntity
// comments for the same invariant: a drift here silently discards the saved
// table (magic mismatch) and the server image boots with no addresses — the
// sensor comes back as soon as its sleepy report arrives, but values stay
// null until then.
//
// Pure and host-tested: the firmware only calls encode / decode.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace core::matter {

// The number of Matter nodes this hub can hold. Must match the commissioner's
// and the server image's kSlots.
inline constexpr std::size_t kAddrSlots = 4;

// The size in bytes an IPv6 address occupies in the blob.
inline constexpr std::size_t kIpv6Len = 16;

// Per-slot: used flag (1), port (2 LE), IPv6 (16) = 19 bytes.
inline constexpr std::size_t kSavedAddrSize = 1 + 2 + kIpv6Len;

// The full blob: 4-byte magic + 4 slots.
inline constexpr std::size_t kSavedAddrsSize = 4 + kAddrSlots * kSavedAddrSize;

inline constexpr std::uint32_t kSavedAddrsMagic = 0x4D544144U;  // "MTAD"

// One slot in memory. `used == false` means "no address saved for this slot"
// (either the slot is empty, or the commissioner has not seen the device's
// operational address yet).
struct SavedAddr {
  bool used = false;
  std::uint16_t port = 0;
  std::uint8_t ipv6[kIpv6Len] = {};
};

struct SavedAddrs {
  SavedAddr slots[kAddrSlots] = {};
};

inline void write_le16(std::uint8_t* p, std::uint16_t v) noexcept {
  p[0] = static_cast<std::uint8_t>(v & 0xFF);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
}

inline std::uint16_t read_le16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>(p[0]) |
         static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline void write_le32(std::uint8_t* p, std::uint32_t v) noexcept {
  p[0] = static_cast<std::uint8_t>(v & 0xFF);
  p[1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
  p[2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
  p[3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
}

inline std::uint32_t read_le32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

// Serialise the address table to `buf`. Returns true on success (the whole
// `kSavedAddrsSize` bytes written), false if the buffer is too small.
inline bool encode_saved_addrs(const SavedAddrs& addrs, std::uint8_t* buf,
                               std::size_t cap) noexcept {
  if (cap < kSavedAddrsSize) return false;
  write_le32(buf, kSavedAddrsMagic);
  std::uint8_t* p = buf + 4;
  for (std::size_t i = 0; i < kAddrSlots; ++i) {
    const SavedAddr& s = addrs.slots[i];
    p[0] = s.used ? 1 : 0;
    write_le16(p + 1, s.port);
    std::memcpy(p + 3, s.ipv6, kIpv6Len);
    p += kSavedAddrSize;
  }
  return true;
}

// Parse a blob into `out`. Returns true only for a blob of the exact right
// length, with the right magic, and with every `used` byte equal to 0 or 1.
// Any other shape is treated as absent: the caller gets an empty table and
// the server image keeps the values null until the device reports.
inline bool decode_saved_addrs(const std::uint8_t* buf, std::size_t len,
                               SavedAddrs& out) noexcept {
  if (buf == nullptr || len != kSavedAddrsSize) return false;
  if (read_le32(buf) != kSavedAddrsMagic) return false;
  SavedAddrs tmp;
  const std::uint8_t* p = buf + 4;
  for (std::size_t i = 0; i < kAddrSlots; ++i) {
    const std::uint8_t used = p[0];
    if (used > 1) return false;
    tmp.slots[i].used = (used == 1);
    tmp.slots[i].port = read_le16(p + 1);
    std::memcpy(tmp.slots[i].ipv6, p + 3, kIpv6Len);
    p += kSavedAddrSize;
  }
  out = tmp;
  return true;
}

}  // namespace core::matter
