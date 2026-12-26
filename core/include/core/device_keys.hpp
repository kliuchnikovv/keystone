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
#include "core/utf8_name.hpp"
#include "core/setup_mode.hpp"
#include "core/sha256.hpp"

namespace core {

/** How many devices a home may have at once. */
inline constexpr std::size_t kMaxDeviceKeys = 8;

/** How long a device's name may be, in bytes (without the terminator).
 *
 * Thirty bytes, not fifteen, and for the same reason every other name in this
 * project carries thirty: fifteen is the limit in CHARACTERS, and a Cyrillic
 * character takes two bytes. At fifteen bytes a hub refused "Телефон Анны" —
 * a name the app offered, validated and accepted — with "bad_args: name", and
 * nothing on screen said the limit was in bytes. */
inline constexpr std::size_t kMaxDeviceNameBytes = 30;

enum class DeviceKind : std::uint8_t { Phone = 0, Browser = 1 };

struct DeviceKey {
  std::uint8_t pub[32];
  char name[kMaxDeviceNameBytes + 1];
  DeviceKind kind;
  std::uint32_t added_at;   // hub uptime seconds, as the event log counts them
  std::uint32_t last_seen;
};

// How long ago a device was last seen. `last_seen` is written with the hub's
// wall clock, so it can only be read against the wall clock: compared with
// uptime it always looks like a moment ago, and a column that always says
// "just now" cannot tell a phone in daily use from one left in a drawer.
enum class SeenAge { Never, ClockUnset, Seconds };

struct Seen {
  SeenAge kind;
  std::uint32_t seconds;
};

// Below this the hub has no real time yet (SNTP has not answered), so a stored
// stamp cannot be subtracted from it. A stamp in the future means the clock
// moved; that is not knowledge either.
inline constexpr std::uint32_t kClockSetFloor = 1600000000u;

inline Seen seen_age(std::uint32_t last_seen, std::uint32_t now_wall) noexcept {
  if (last_seen == 0) return Seen{SeenAge::Never, 0};
  if (now_wall < kClockSetFloor || now_wall < last_seen) return Seen{SeenAge::ClockUnset, 0};
  return Seen{SeenAge::Seconds, now_wall - last_seen};
}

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
    copy_utf8_truncated(name, slot->name, sizeof(slot->name));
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
  static constexpr std::uint8_t kVersion = 2;     // v1 had a 16-byte name field
  static constexpr std::uint8_t kVersion1 = 1;
  static constexpr std::size_t kHeaderSize = 6;   // magic(4) + version(1) + count(1)
  static constexpr std::size_t kEntrySize = 72;   // pub(32) + name(31) + kind(1) + 4 + 4
  static constexpr std::size_t kEntrySizeV1 = 57; // pub(32) + name(16) + kind(1) + 4 + 4
  static constexpr std::size_t kNameFieldV1 = 16;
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
      out[at + 63] = static_cast<std::uint8_t>(k.kind);
      detail::put_u32_le(out + at + 64, k.added_at);
      detail::put_u32_le(out + at + 68, k.last_seen);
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
    // A blob written by an older firmware still loads: the alternative is a
    // hub that forgets every allowed device on an update, which locks the
    // household out of its own home and leaves no way back but a serial cable.
    const bool v1 = in[4] == kVersion1;
    if (in[4] != kVersion && !v1) return false;
    const std::size_t entry = v1 ? kEntrySizeV1 : kEntrySize;
    const std::size_t name_field = v1 ? kNameFieldV1 : sizeof(keys_[0].name);
    const std::size_t n = in[5];
    if (n > kMaxDeviceKeys) return false;
    if (len < kHeaderSize + n * entry) return false;

    // Read into a local table first, so a failure partway cannot leave half
    // the list in place.
    DeviceKeys staged;
    std::size_t at = kHeaderSize;
    for (std::size_t i = 0; i < n; ++i) {
      DeviceKey& k = staged.keys_[i];
      std::memcpy(k.pub, in + at, 32);
      std::memcpy(k.name, in + at + 32, name_field);
      k.name[name_field - 1] = '\0';  // a blob must not hand us a runaway string
      const std::uint8_t kind = in[at + 32 + name_field];
      if (kind > static_cast<std::uint8_t>(DeviceKind::Browser)) return false;
      k.kind = static_cast<DeviceKind>(kind);
      k.added_at = detail::get_u32_le(in + at + 33 + name_field);
      k.last_seen = detail::get_u32_le(in + at + 37 + name_field);
      at += entry;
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

/**
 * The one phone waiting to be let in.
 *
 * A key the hub does not know still completes the handshake — otherwise a new
 * phone could never get in without the console — but the client that owns it
 * sits here, with no snapshot, no events and no commands, until somebody
 * already inside says yes. It does NOT take one of the hub's client slots: a
 * stranger knocking must not lock out the person holding an allowed phone.
 *
 * One entry, ten minutes, memory only. One entry because the person is looking
 * at the app now and the phone that just knocked is the one in their hand; ten
 * minutes so an abandoned request does not sit there waiting for somebody who
 * has put the phone down; memory only because a request that survived a reboot
 * would be a request nobody remembers making.
 *
 * The cost of letting an unknown key finish the handshake is that anyone in
 * reach can occupy this one slot, and a real new phone then has to knock
 * again. The alternative — refusing unknown keys outright — means no phone
 * can ever be added without the console, which is worse for every household
 * that has one. The handshake rate limit is what keeps the cost to the queue
 * rather than to the processor.
 */
class PendingDevice {
 public:
  static constexpr std::uint32_t kWindowSeconds = 600;

  void arrive(const std::uint8_t pub[32], DeviceKind kind, std::uint32_t now_s) noexcept {
    std::memcpy(key_, pub, 32);
    kind_ = kind;
    at_ = now_s;
    waiting_ = true;
  }

  void clear() noexcept {
    waiting_ = false;
    std::memset(key_, 0, sizeof(key_));
    at_ = 0;
  }

  bool waiting() const noexcept { return waiting_; }

  /** Whether a request is still open at this moment. */
  bool waiting_at(std::uint32_t now_s) const noexcept {
    return waiting_ && now_s >= at_ && now_s - at_ <= kWindowSeconds;
  }

  const std::uint8_t* key() const noexcept { return key_; }
  DeviceKind kind() const noexcept { return kind_; }
  std::uint32_t arrived_at() const noexcept { return at_; }

  /** By fingerprint, because that is all the app was ever shown. */
  bool matches(const char* fingerprint) const noexcept {
    if (!waiting_ || fingerprint == nullptr) return false;
    char fp[20];
    DeviceKeys::fingerprint(key_, fp);
    return std::strcmp(fp, fingerprint) == 0;
  }

 private:
  std::uint8_t key_[32] = {};
  DeviceKind kind_ = DeviceKind::Phone;
  std::uint32_t at_ = 0;
  bool waiting_ = false;
};


}  // namespace core
