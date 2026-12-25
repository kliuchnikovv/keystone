// DeviceKeys: the phones and browsers this hub lets in.
//
// With end-to-end encryption a device's key IS its identity — there is nothing
// else to check, and nothing the relay could check on the hub's behalf (design
// doc §5.2). So this table is the hub's whole answer to "who may control this
// home", and `find()` is the gate: a handshake whose static key is not here
// does not become a session.
//
// It replaces the single shared `webtoken`. A token can only be changed, which
// means changing it for everybody; a list can lose one entry, so a phone left
// in a taxi is removed without the rest of the family noticing.
//
// Allocation-free, fixed capacity, portable, with its own NVS blob — the same
// shape as entity_names/entity_rooms/entity_icons next door.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/endian.hpp"
#include "core/matter_identity.hpp"
#include "core/setup_mode.hpp"
#include "core/sha256.hpp"

namespace core {

/** How many devices a home may have at once. */
inline constexpr std::size_t kMaxDeviceKeys = 8;

/** How long a device's name may be, in bytes (without the terminator). */
inline constexpr std::size_t kMaxDeviceNameBytes = 15;

enum class DeviceKind : std::uint8_t { Phone = 0, Browser = 1 };

struct DeviceKey {
  std::uint8_t pub[32];
  char name[kMaxDeviceNameBytes + 1];
  DeviceKind kind;
  std::uint32_t added_at;   // hub uptime seconds, as the event log counts them
  std::uint32_t last_seen;
};

class DeviceKeys {
 public:
  // Adds a device, or renames one that is already allowed. A key that is
  // already here keeps its `added_at`: renaming a phone does not make it a
  // newcomer. Returns false only when the table is full.
  bool add(const std::uint8_t pub[32], const char* name, DeviceKind kind,
           std::uint32_t now) noexcept {
    DeviceKey* slot = mutable_find(pub);
    if (slot == nullptr) {
      if (count_ >= kMaxDeviceKeys) return false;
      slot = &keys_[count_++];
      std::memcpy(slot->pub, pub, 32);
      slot->added_at = now;
      slot->last_seen = now;
    }
    // Cut a long name at a character boundary, never inside a UTF-8 sequence:
    // the name is the person's own words and travels back to them in the app.
    matter::node_label_for(name, slot->name, sizeof(slot->name));
    slot->kind = kind;
    return true;
  }

  const DeviceKey* find(const std::uint8_t pub[32]) const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (std::memcmp(keys_[i].pub, pub, 32) == 0) return &keys_[i];
    }
    return nullptr;
  }

  bool remove(const std::uint8_t pub[32]) noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (std::memcmp(keys_[i].pub, pub, 32) != 0) continue;
      for (std::size_t j = i + 1; j < count_; ++j) keys_[j - 1] = keys_[j];
      --count_;
      keys_[count_] = DeviceKey{};
      return true;
    }
    return false;
  }

  void touch(const std::uint8_t pub[32], std::uint32_t now) noexcept {
    DeviceKey* slot = mutable_find(pub);
    if (slot != nullptr) slot->last_seen = now;
  }

  void clear() noexcept {
    for (std::size_t i = 0; i < kMaxDeviceKeys; ++i) keys_[i] = DeviceKey{};
    count_ = 0;
  }

  std::size_t count() const noexcept { return count_; }

  const DeviceKey* at(std::size_t i) const noexcept {
    return (i < count_) ? &keys_[i] : nullptr;
  }

  // --- the NVS blob -------------------------------------------------------

  static constexpr std::uint32_t kMagic = 0x4b44564bu;  // "KVDK"
  static constexpr std::uint8_t kVersion = 1;
  static constexpr std::size_t kHeaderSize = 6;   // magic(4) + version(1) + count(1)
  static constexpr std::size_t kEntrySize = 57;   // pub(32) + name(16) + kind(1) + 4 + 4
  static constexpr std::size_t kMaxBlob = kHeaderSize + kMaxDeviceKeys * kEntrySize;

  /** Bytes written, or 0 if they do not fit. */
  std::size_t save(std::uint8_t* out, std::size_t cap) const noexcept {
    const std::size_t need = kHeaderSize + count_ * kEntrySize;
    if (out == nullptr || cap < need) return 0;
    detail::put_u32_le(out, kMagic);
    out[4] = kVersion;
    out[5] = static_cast<std::uint8_t>(count_);
    std::size_t at = kHeaderSize;
    for (std::size_t i = 0; i < count_; ++i) {
      const DeviceKey& k = keys_[i];
      std::memcpy(out + at, k.pub, 32);
      std::memcpy(out + at + 32, k.name, sizeof(k.name));
      out[at + 48] = static_cast<std::uint8_t>(k.kind);
      detail::put_u32_le(out + at + 49, k.added_at);
      detail::put_u32_le(out + at + 53, k.last_seen);
      at += kEntrySize;
    }
    return at;
  }

  // All or nothing. A blob that is damaged anywhere leaves the table EMPTY,
  // never half-read: a half-read list of who may open the door is worse than
  // no list, because the hub would not know it was missing anyone — and worse
  // still if the damage invented an entry.
  bool load(const std::uint8_t* in, std::size_t len) noexcept {
    clear();
    if (in == nullptr || len < kHeaderSize) return false;
    if (detail::get_u32_le(in) != kMagic) return false;
    if (in[4] != kVersion) return false;
    const std::size_t n = in[5];
    if (n > kMaxDeviceKeys) return false;
    if (len < kHeaderSize + n * kEntrySize) return false;

    // Read into a local table first, so a failure partway cannot leave half
    // the list in place.
    DeviceKeys staged;
    std::size_t at = kHeaderSize;
    for (std::size_t i = 0; i < n; ++i) {
      DeviceKey& k = staged.keys_[i];
      std::memcpy(k.pub, in + at, 32);
      std::memcpy(k.name, in + at + 32, sizeof(k.name));
      k.name[sizeof(k.name) - 1] = '\0';  // a blob must not hand us a runaway string
      const std::uint8_t kind = in[at + 48];
      if (kind > static_cast<std::uint8_t>(DeviceKind::Browser)) return false;
      k.kind = static_cast<DeviceKind>(kind);
      k.added_at = detail::get_u32_le(in + at + 49);
      k.last_seen = detail::get_u32_le(in + at + 53);
      at += kEntrySize;
    }
    staged.count_ = n;
    *this = staged;
    return true;
  }

  // --- what a person compares --------------------------------------------

  // "ABCD-EF12-3456-7890": sixteen characters of the setup alphabet, which has
  // no 0/O and no 1/I/L, so nobody mistypes it reading it off a screen.
  //
  // Nine bytes of the digest, not ten: sixteen characters of a 31-character
  // alphabet carry about 79 bits, so ten bytes (80 bits) could not be shown
  // without two different keys sometimes printing the same string — and this
  // string is what a person looks at to decide whether to let a phone in.
  static void fingerprint(const std::uint8_t pub[32], char out[20]) noexcept {
    std::uint8_t digest[32];
    Sha256 sha;
    sha.update(pub, 32);
    sha.finish(digest);

    // The first nine bytes as one big-endian number, emitted base-31.
    std::uint64_t hi = 0;  // bytes 0..0 (8 bits)
    std::uint64_t lo = 0;  // bytes 1..8 (64 bits)
    hi = digest[0];
    for (int i = 1; i < 9; ++i) lo = (lo << 8) | digest[i];

    char sym[16];
    const std::uint64_t base = 31;
    for (int i = 15; i >= 0; --i) {
      // Divide the 72-bit number (hi:lo) by 31, long-division style.
      const std::uint64_t rem_hi = hi % base;
      const std::uint64_t q_hi = hi / base;
      // lo + rem_hi * 2^64, divided by 31, without a 128-bit type: split lo.
      const std::uint64_t lo_high = (lo >> 32) | (rem_hi << 32);
      const std::uint64_t q_lo_high = lo_high / base;
      const std::uint64_t r1 = lo_high % base;
      const std::uint64_t lo_low = (lo & 0xffffffffull) | (r1 << 32);
      const std::uint64_t q_lo_low = lo_low / base;
      const std::uint64_t r2 = lo_low % base;

      sym[i] = kSetupAlphabet[r2];
      hi = q_hi;
      lo = (q_lo_high << 32) | q_lo_low;
    }

    std::size_t w = 0;
    for (int i = 0; i < 16; ++i) {
      if (i > 0 && i % 4 == 0) out[w++] = '-';
      out[w++] = sym[i];
    }
    out[w] = '\0';
  }

 private:
  DeviceKey* mutable_find(const std::uint8_t pub[32]) noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (std::memcmp(keys_[i].pub, pub, 32) == 0) return &keys_[i];
    }
    return nullptr;
  }

  DeviceKey keys_[kMaxDeviceKeys]{};
  std::size_t count_ = 0;
};

}  // namespace core
