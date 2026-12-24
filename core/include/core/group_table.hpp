// GroupTable: fixed-capacity, allocation-free table of device groups. A group is a handful of
// switchable devices treated as one thing ("the lamps"): it can be turned on, turned off and
// — unlike a scene, which is a snapshot of absolute values — toggled.
//
// The table stores and persists; it knows neither the registry nor the dispatcher. Which way a
// toggle goes, and who gets a command, live in the free functions below so that the firmware and
// the console share one rule (and host tests can prove it).
//
// A group is referred to by a stable id (1..255) that fits one byte, because a remote's key
// stores it in `Binding::attr` the way it stores a scene id. Ids reach storage that outlives the
// group, so a deleted group's id is handed out last (see free_id).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/endian.hpp"

namespace core {

// A key that switches a group stores an ordinary binding whose entity is this reserved id and
// whose attr is the group's id. Real entities are 0x0100.., chips 1..15, scenes use 0xFFFE.
inline constexpr std::uint16_t kGroupTarget = 0xFFFD;

/** What a group is asked to do. `Toggle` decides its direction from the members' state. */
enum class GroupOp : std::uint8_t { On, Off, Toggle };

template <std::size_t MaxGroups = 16, std::size_t MaxMembers = 8>
class GroupTable {
 public:
  static constexpr std::uint16_t kMagic = 0x4752;  // 'GR'
  static constexpr std::uint8_t kVersion = 1;
  static constexpr std::size_t kHeaderSize = 6;  // magic u16, version u8, last id u8, count u16
  static constexpr std::size_t kNameCap = 24;    // NUL-padded on the wire
  static constexpr std::size_t kRoomCap = 24;
  static constexpr std::size_t kMaxGroups = MaxGroups;
  static constexpr std::size_t kMaxMembers = MaxMembers;
  // id u8, visible u8, name, room, count u8, members u16 LE — fixed width, so a truncated blob
  // is caught by its length alone.
  static constexpr std::size_t kEntryWire = 1 + 1 + kNameCap + kRoomCap + 1 + MaxMembers * 2;

  struct Group {
    bool active = false;
    std::uint8_t id = 0;
    bool visible = true;
    char name[kNameCap] = {};
    char room[kRoomCap] = {};
    std::uint8_t count = 0;
    std::uint16_t members[MaxMembers] = {};
  };

  /** Create a group (`id == 0`) or replace the one with that id, keeping the id. Returns the
   *  slot, or -1 when the name or room does not fit, a visible group has no name, the member
   *  list is empty or too long, `id` names no group, or the table is full. */
  int put(std::uint8_t id, const char* name, bool visible, const char* room,
          const std::uint16_t* members, std::size_t n) noexcept {
    if (members == nullptr || n == 0 || n > MaxMembers) return -1;
    for (std::size_t i = 0; i < n; ++i) {
      if (members[i] == 0) return -1;
      for (std::size_t k = 0; k < i; ++k) {
        if (members[k] == members[i]) return -1;
      }
    }
    const std::size_t name_len = name == nullptr ? 0 : std::strlen(name);
    if (name == nullptr && visible) return -1;
    if (name_len >= kNameCap) return -1;
    if (visible && name_len == 0) return -1;
    const std::size_t room_len = room == nullptr ? 0 : std::strlen(room);
    if (room_len >= kRoomCap) return -1;

    int slot = -1;
    if (id != 0) {
      slot = slot_of(id);
      if (slot < 0) return -1;  // an unknown id is a mistake, not a licence to create
    } else {
      for (std::size_t i = 0; i < MaxGroups; ++i) {
        if (!items_[i].active) {
          slot = static_cast<int>(i);
          break;
        }
      }
      if (slot < 0) return -1;
    }

    Group& g = items_[static_cast<std::size_t>(slot)];
    const std::uint8_t keep = id != 0 ? id : next_id();
    g = Group{};
    g.active = true;
    g.id = keep;
    g.visible = visible;
    if (name_len > 0) std::memcpy(g.name, name, name_len);
    if (room_len > 0) std::memcpy(g.room, room, room_len);
    g.count = static_cast<std::uint8_t>(n);
    for (std::size_t i = 0; i < n; ++i) g.members[i] = members[i];
    return slot;
  }

  std::uint8_t id_at(int slot) const noexcept {
    if (slot < 0 || static_cast<std::size_t>(slot) >= MaxGroups) return 0;
    const Group& g = items_[static_cast<std::size_t>(slot)];
    return g.active ? g.id : 0;
  }

  bool remove(std::uint8_t id) noexcept {
    const int slot = slot_of(id);
    if (slot < 0) return false;
    items_[static_cast<std::size_t>(slot)].active = false;
    return true;
  }

  void clear() noexcept {
    for (auto& g : items_) g.active = false;
  }

  const Group* find_by_id(std::uint8_t id) const noexcept {
    const int slot = slot_of(id);
    return slot < 0 ? nullptr : &items_[static_cast<std::size_t>(slot)];
  }

  const Group* get(std::size_t slot) const noexcept {
    return (slot < MaxGroups && items_[slot].active) ? &items_[slot] : nullptr;
  }

  std::size_t active_count() const noexcept {
    std::size_t n = 0;
    for (const auto& g : items_) {
      if (g.active) ++n;
    }
    return n;
  }

  /** The device is gone for good: take it out of every group. A group left with no members is
   *  deleted — an empty group is not a thing anyone asked for. True when something changed. */
  bool drop_member(std::uint16_t entity) noexcept {
    bool changed = false;
    for (auto& g : items_) {
      if (!g.active) continue;
      std::size_t w = 0;
      for (std::size_t i = 0; i < g.count; ++i) {
        if (g.members[i] == entity) continue;
        g.members[w++] = g.members[i];
      }
      if (w == g.count) continue;
      changed = true;
      g.count = static_cast<std::uint8_t>(w);
      if (w == 0) g.active = false;
    }
    return changed;
  }

  /** Is this device inside a group? With `visible_only`, only a group the person can see counts
   *  — that is the one that hides the device from the room's grid. */
  bool holds(std::uint16_t entity, bool visible_only) const noexcept {
    for (const auto& g : items_) {
      if (!g.active || (visible_only && !g.visible)) continue;
      for (std::size_t i = 0; i < g.count; ++i) {
        if (g.members[i] == entity) return true;
      }
    }
    return false;
  }

  std::size_t serialized_size() const noexcept { return kHeaderSize + active_count() * kEntryWire; }

  std::size_t save(void* out, std::size_t cap) const noexcept {
    if (out == nullptr || cap < serialized_size()) return 0;
    auto* p = static_cast<std::uint8_t*>(out);
    detail::put_u16_le(p, kMagic);
    p[2] = kVersion;
    p[3] = last_id_;  // so a reload does not start handing out ids from the beginning again
    detail::put_u16_le(p + 4, static_cast<std::uint16_t>(active_count()));
    std::size_t off = kHeaderSize;
    for (const auto& g : items_) {
      if (!g.active) continue;
      std::memset(p + off, 0, kEntryWire);
      p[off] = g.id;
      p[off + 1] = g.visible ? 1u : 0u;
      std::memcpy(p + off + 2, g.name, std::strlen(g.name));
      std::memcpy(p + off + 2 + kNameCap, g.room, std::strlen(g.room));
      p[off + 2 + kNameCap + kRoomCap] = g.count;
      for (std::size_t i = 0; i < g.count; ++i) {
        detail::put_u16_le(p + off + 3 + kNameCap + kRoomCap + i * 2, g.members[i]);
      }
      off += kEntryWire;
    }
    return off;
  }

  /** Replace every group with those in the buffer. All-or-nothing: a corrupt, truncated or
   *  oversized buffer changes nothing and returns false, so a bad blob leaves the hub with no
   *  groups rather than with invented ones. */
  bool load(const void* in, std::size_t len) noexcept {
    if (in == nullptr || len < kHeaderSize) return false;
    const auto* p = static_cast<const std::uint8_t*>(in);
    if (detail::get_u16_le(p) != kMagic || p[2] != kVersion) return false;
    const std::size_t n = detail::get_u16_le(p + 4);
    if (n > MaxGroups || len < kHeaderSize + n * kEntryWire) return false;

    Group loaded[MaxGroups];
    std::size_t off = kHeaderSize;
    for (std::size_t i = 0; i < n; ++i, off += kEntryWire) {
      Group& g = loaded[i];
      g.id = p[off];
      if (g.id == 0) return false;
      for (std::size_t k = 0; k < i; ++k) {
        if (loaded[k].id == g.id) return false;
      }
      if (p[off + 1] > 1) return false;
      g.visible = p[off + 1] != 0;
      if (p[off + 2 + kNameCap - 1] != 0 || p[off + 2 + kNameCap + kRoomCap - 1] != 0) {
        return false;  // not NUL-terminated within its field
      }
      std::memcpy(g.name, p + off + 2, kNameCap);
      std::memcpy(g.room, p + off + 2 + kNameCap, kRoomCap);
      if (g.visible && g.name[0] == '\0') return false;
      const std::size_t count = p[off + 2 + kNameCap + kRoomCap];
      if (count == 0 || count > MaxMembers) return false;
      g.count = static_cast<std::uint8_t>(count);
      for (std::size_t m = 0; m < count; ++m) {
        g.members[m] = detail::get_u16_le(p + off + 3 + kNameCap + kRoomCap + m * 2);
        if (g.members[m] == 0) return false;
        for (std::size_t k = 0; k < m; ++k) {
          if (g.members[k] == g.members[m]) return false;
        }
      }
      g.active = true;
    }

    clear();
    for (std::size_t i = 0; i < n; ++i) items_[i] = loaded[i];
    last_id_ = p[3];
    for (const auto& g : items_) {  // a blob written before this field, or a damaged one
      if (g.active && g.id > last_id_) last_id_ = g.id;
    }
    return true;
  }

 private:
  int slot_of(std::uint8_t id) const noexcept {
    if (id == 0) return -1;
    for (std::size_t i = 0; i < MaxGroups; ++i) {
      if (items_[i].active && items_[i].id == id) return static_cast<int>(i);
    }
    return -1;
  }

  /** The next id, counted on from the last one handed out — never from the groups that happen
   *  to exist now. A remote's key stores the id, not the group, so an id freed by a delete must
   *  not come back at once: deleting the newest group and making another would otherwise point
   *  that key at a group its owner never chose. The counter is saved with the table, so a reboot
   *  does not restart it. Only after 255 groups in the hub's life does it wrap and fill gaps. */
  std::uint8_t next_id() noexcept {
    for (std::uint16_t step = 1; step <= 255; ++step) {
      const auto candidate = static_cast<std::uint8_t>(((last_id_ + step - 1) % 255) + 1);
      if (slot_of(candidate) < 0) {
        last_id_ = candidate;
        return candidate;
      }
    }
    return 0;
  }

  Group items_[MaxGroups];
  std::uint8_t last_id_ = 0;
};

/** Which way a group should go. `known(entity, bool& on) -> bool` answers false when the hub has
 *  no value for that device yet.
 *
 *  Toggle: a member that is on — **or whose state is unknown** — counts as on, so the group goes
 *  off if any of them might be lit. After a reboot nothing is known, and the first press turns
 *  everything off: guaranteeing nothing either way, this is the safer way to be wrong. */
template <typename Group, typename Known>
bool group_target(const Group& g, GroupOp op, Known&& known) {
  if (op != GroupOp::Toggle) return op == GroupOp::On;
  for (std::size_t i = 0; i < g.count; ++i) {
    bool on = false;
    if (!known(g.members[i], on) || on) return false;
  }
  return true;
}

/** Put the group in `target` through `send(entity) -> bool` (true = the command was accepted).
 *  A member already in that state is left alone — switching off what is off is radio traffic and
 *  a line in the journal for nothing; a member whose state is unknown is commanded. Returns how
 *  many commands were accepted, so a member that has since disappeared is not counted. */
template <typename Group, typename Known, typename Send>
std::size_t apply_group(const Group& g, bool target, Known&& known, Send&& send) {
  std::size_t sent = 0;
  for (std::size_t i = 0; i < g.count; ++i) {
    bool on = false;
    if (known(g.members[i], on) && on == target) continue;
    if (send(g.members[i])) ++sent;
  }
  return sent;
}

}  // namespace core
