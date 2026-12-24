// EntityIcons: entity_id -> what the device actually is ("kettle", "garland").
//
// The names table (core/entity_names.hpp) says how a device is *called*, the rooms
// table (core/entity_rooms.hpp) says *where it is*; this one says *what it is for*.
// A smart socket is a socket to the radio, but to the person it is the kettle, the
// Christmas lights or the heater - and that purpose is what the app draws an icon
// from, and later what it can suggest automations from.
//
// The purpose is a short slug ("kettle"), not a number: the app can grow its set of
// glyphs without a firmware migration, and a hub that has never heard of a slug
// stores and returns it unchanged. Resolving a slug to a picture is the app's job;
// the hub only remembers what the person chose.
//
// Allocation-free, fixed capacity, portable: the brain keeps it in NVS and the
// app protocol carries it in the snapshot.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/endian.hpp"

namespace core {

/** How long a purpose slug may be, in bytes (without the terminator). */
inline constexpr std::size_t kMaxIconSlugBytes = 15;

// A slug is lower-case ASCII: a letter first, then letters, digits or '-', and no
// '-' at the end. Deliberately narrow - it travels in JSON, in NVS and in file
// names on the design side, and a slug that needs quoting anywhere is a slug that
// will be got wrong somewhere.
inline bool valid_icon_slug(const char* s) noexcept {
  if (s == nullptr) return false;
  if (!(s[0] >= 'a' && s[0] <= 'z')) return false;
  std::size_t len = 0;
  while (s[len] != '\0') {
    const char c = s[len];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    if (!ok) return false;
    if (++len > kMaxIconSlugBytes) return false;
  }
  return s[len - 1] != '-';
}

template <std::size_t MaxEntities = 64, std::size_t MaxIconLen = kMaxIconSlugBytes + 1>
class EntityIcons {
 public:
  static constexpr std::uint16_t kMagic = 0x4943;  // 'IC'
  static constexpr std::uint8_t  kVersion = 1;
  static constexpr std::size_t   kHeaderSize = 6;
  static constexpr std::size_t   kEntryWireSize = 2 + MaxIconLen;
  static constexpr std::size_t   kMaxEntities = MaxEntities;
  static constexpr std::size_t   kMaxIconLen = MaxIconLen;

  // Say what a device is for. Fails when the slug is not a slug, is too long for
  // this table, or the table is full and this device is not in it yet.
  bool set_icon(std::uint16_t id, const char* icon) noexcept {
    if (!valid_icon_slug(icon)) return false;
    const std::size_t len = std::strlen(icon);
    if (len >= MaxIconLen) return false;

    for (std::size_t i = 0; i < count_; ++i) {
      if (entries_[i].id == id) {
        std::memcpy(entries_[i].icon, icon, len + 1);
        return true;
      }
    }
    if (count_ >= MaxEntities) return false;
    entries_[count_].id = id;
    std::memcpy(entries_[count_].icon, icon, len + 1);
    ++count_;
    return true;
  }

  // Forget what a device is for: the app goes back to the icon of its type.
  // True when the device had a purpose.
  bool clear_icon(std::uint16_t id) noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (entries_[i].id == id) {
        entries_[i] = entries_[count_ - 1];
        --count_;
        return true;
      }
    }
    return false;
  }

  // What a device is for, or nullptr when the person never said.
  const char* get_icon(std::uint16_t id) const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (entries_[i].id == id) return entries_[i].icon;
    }
    return nullptr;
  }

  std::size_t size() const noexcept { return count_; }

  // Enumerate the entry at index [0, size()).
  bool entry_at(std::size_t index, std::uint16_t& id, const char*& icon) const noexcept {
    if (index >= count_) return false;
    id = entries_[index].id;
    icon = entries_[index].icon;
    return true;
  }

  // The bytes the table needs when it is saved.
  std::size_t serialized_size() const noexcept {
    return kHeaderSize + count_ * kEntryWireSize;
  }

  // Save into a buffer. Returns the bytes written, or 0 when it does not fit.
  std::size_t save(void* out_buf, std::size_t out_cap) const noexcept {
    if (out_buf == nullptr) return 0;
    const std::size_t required = serialized_size();
    if (out_cap < required) return 0;

    auto* p = static_cast<std::uint8_t*>(out_buf);
    detail::put_u16_le(p + 0, kMagic);
    p[2] = kVersion;
    p[3] = 0;  // reserved
    detail::put_u16_le(p + 4, static_cast<std::uint16_t>(count_));

    std::size_t off = kHeaderSize;
    for (std::size_t i = 0; i < count_; ++i) {
      detail::put_u16_le(p + off, entries_[i].id);
      off += 2;
      std::memset(p + off, 0, MaxIconLen);
      std::strncpy(reinterpret_cast<char*>(p + off), entries_[i].icon, MaxIconLen - 1);
      off += MaxIconLen;
    }
    return required;
  }

  // Load from a saved buffer. A corrupt blob leaves the table empty (the caller
  // keeps the old one and says so).
  bool load(const void* in_buf, std::size_t in_len) noexcept {
    if (in_buf == nullptr || in_len < kHeaderSize) return false;
    const auto* p = static_cast<const std::uint8_t*>(in_buf);
    if (detail::get_u16_le(p + 0) != kMagic) return false;
    if (p[2] != kVersion) return false;

    const std::uint16_t num_entries = detail::get_u16_le(p + 4);
    if (num_entries > MaxEntities) return false;
    if (in_len < kHeaderSize + static_cast<std::size_t>(num_entries) * kEntryWireSize) return false;

    clear();
    std::size_t off = kHeaderSize;
    for (std::size_t i = 0; i < num_entries; ++i) {
      const std::uint16_t id = detail::get_u16_le(p + off);
      off += 2;
      char icon[MaxIconLen + 1] = {};
      std::memcpy(icon, p + off, MaxIconLen);
      icon[MaxIconLen] = '\0';
      off += MaxIconLen;
      if (!set_icon(id, icon)) {
        clear();  // half a table is worse than none: the caller keeps what it had
        return false;
      }
    }
    return true;
  }

  void clear() noexcept { count_ = 0; }

 private:
  struct StorageEntry {
    std::uint16_t id;
    char          icon[MaxIconLen];
  };

  StorageEntry entries_[MaxEntities] = {};
  std::size_t  count_ = 0;
};

}  // namespace core
