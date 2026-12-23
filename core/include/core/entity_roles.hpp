// EntityRoles: entity_id -> what the device is *used for* ("lamp", "kettle").
//
// A plug is not an appliance. The radio can only say what a device *is* — On/Off
// plus metering makes a `switch` (core/zcl_profile.hpp) — but in a home that
// socket is the Christmas lights, the kettle or a bedside lamp, and that is what
// the person looks for on a grid of tiles. The role is that answer: it changes
// the icon and the words the app shows, and nothing else. `device_type` stays
// what the radio declared, so the Matter device type and SPEC §6.1 are unaffected.
//
// The role is stored as a slug ("string_lights"), not as an enum, on purpose:
// the dictionary of appliances lives in the app, which draws the glyphs. A new
// appliance is then an app release, not a hub reflash, and there is no second
// copy of the dictionary in the firmware to drift out of step. The hub only
// checks the shape of the slug (core/app_requests.hpp); a slug the app does not
// know falls back to the icon of the device type.
//
// Allocation-free, fixed capacity, portable: the brain keeps it in NVS and the
// app protocol carries it in the snapshot. Same shape as core/entity_rooms.hpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/endian.hpp"

namespace core {

template <std::size_t MaxEntities = 64, std::size_t MaxRoleLen = 16>
class EntityRoles {
 public:
  static constexpr std::uint16_t kMagic = 0x4C52;  // 'RL'
  static constexpr std::uint8_t  kVersion = 1;
  static constexpr std::size_t   kHeaderSize = 6;
  static constexpr std::size_t   kEntryWireSize = 2 + MaxRoleLen;
  static constexpr std::size_t   kMaxEntities = MaxEntities;
  static constexpr std::size_t   kMaxRoleLen = MaxRoleLen;

  // Say what a device is for. Fails when the slug is empty, too long, or the
  // table is full and this device is not in it yet.
  bool set_role(std::uint16_t id, const char* role) noexcept {
    if (role == nullptr || role[0] == '\0') return false;
    std::size_t len = 0;
    while (role[len] != '\0') {
      if (++len >= MaxRoleLen) return false;
    }

    for (std::size_t i = 0; i < count_; ++i) {
      if (entries_[i].id == id) {
        std::memcpy(entries_[i].role, role, len + 1);
        return true;
      }
    }
    if (count_ >= MaxEntities) return false;
    entries_[count_].id = id;
    std::memcpy(entries_[count_].role, role, len + 1);
    ++count_;
    return true;
  }

  // Forget what a device is for: it goes back to the icon of its device type.
  // True when it had a role.
  bool clear_role(std::uint16_t id) noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (entries_[i].id == id) {
        entries_[i] = entries_[count_ - 1];
        --count_;
        return true;
      }
    }
    return false;
  }

  // The role of a device, or nullptr when it has none.
  const char* get_role(std::uint16_t id) const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (entries_[i].id == id) return entries_[i].role;
    }
    return nullptr;
  }

  // How many devices have a role.
  std::size_t size() const noexcept { return count_; }

  // Enumerate the entry at index [0, size()).
  bool entry_at(std::size_t index, std::uint16_t& id, const char*& role) const noexcept {
    if (index >= count_) return false;
    id = entries_[index].id;
    role = entries_[index].role;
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
      std::memset(p + off, 0, MaxRoleLen);
      std::strncpy(reinterpret_cast<char*>(p + off), entries_[i].role, MaxRoleLen - 1);
      off += MaxRoleLen;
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
      char role[MaxRoleLen + 1] = {};
      std::memcpy(role, p + off, MaxRoleLen);
      role[MaxRoleLen] = '\0';
      off += MaxRoleLen;
      if (!set_role(id, role)) {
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
    char          role[MaxRoleLen];
  };

  StorageEntry entries_[MaxEntities] = {};
  std::size_t  count_ = 0;
};

}  // namespace core
