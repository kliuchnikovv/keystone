// EntityRegistry: entity_id -> { chip_id, device_type, attributes[], state }.
//
// Populated by DECLARE, cleared per-chip on a boot_id change (SPEC §7, §4.4).
// Fixed-capacity and allocation-free so it runs on the brain MCU; the caps are
// template parameters (SPEC: tens to low hundreds of entities, a few attrs each).
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/entity_icons.hpp"
#include "core/entity_names.hpp"
#include "core/entity_rooms.hpp"
#include "hubproto/payload.hpp"

namespace core {

// One attribute: its declared descriptor plus the latest state value.
struct AttrState {
  std::uint8_t         attr_id;
  hubproto::ValueType  value_type;
  std::uint8_t         flags;
  hubproto::Value      value;      // valid only when has_value
  bool                 has_value;  // false until the first STATE (Phase 4)
};

template <std::size_t MaxAttrs>
struct EntityT {
  std::uint16_t       entity_id;
  std::uint8_t        chip_id;
  hubproto::DeviceType device_type;
  std::uint8_t        attr_count;
  AttrState           attrs[MaxAttrs];
  bool                in_use;
};

template <std::size_t MaxEntities = 64, std::size_t MaxAttrs = 8,
          std::size_t MaxNameLen = 32>
class EntityRegistry {
 public:
  using Entity = EntityT<MaxAttrs>;
  using Names = EntityNames<MaxEntities, MaxNameLen>;
  using Rooms = EntityRooms<MaxEntities>;
  using Icons = EntityIcons<MaxEntities>;

  /** How many entities the table holds. A caller that needs a buffer for them
   * (the radio coordinator, when it reports the entities it drops) sizes it
   * with this. */
  static constexpr std::size_t kMaxEntities = MaxEntities;

  /** How long a name may be, in bytes (without the terminator). Buffers that hold a
   * name have to be at least this big - the compiler checks that, too. */
  static constexpr std::size_t kMaxNameLen = MaxNameLen;

  // Add or replace an entity from a decoded DECLARE, owned by `chip_id`. Returns
  // false if the entity has more than MaxAttrs attributes or the table is full.
  bool declare(std::uint8_t chip_id, const hubproto::DeclareView& view) noexcept;

  /**
   * Add an entity that no chip owns — a phone that reports its presence
   * (core/presence.hpp). It is owned by `chip_id` like any other, so the chip
   * bookkeeping stays consistent, but it never disappears on a chip resync.
   *
   * The attributes are given one by one. Returns false if the table is full, the
   * entity has too many attributes, or an attribute's type is not known.
   */
  bool declare_virtual(std::uint8_t chip_id, std::uint16_t entity_id,
                       hubproto::DeviceType device_type,
                       const hubproto::AttrDecl* attrs, std::uint8_t count) noexcept;

  // Number of live entities.
  std::size_t size() const noexcept;

  // Find a live entity by id, or nullptr.
  const Entity* find(std::uint16_t entity_id) const noexcept;

  // Find a live entity by name, or nullptr.
  const Entity* find_by_name(const char* name) const noexcept {
    std::uint16_t id = 0;
    if (!names_.get_id(name, id)) return nullptr;
    return find(id);
  }

  // Resolve a string (name or hex/dec literal) to an entity id.
  bool resolve(const char* str, std::uint16_t& out_id) const noexcept {
    return names_.resolve(str, out_id);
  }

  // Names management
  Names& names() noexcept { return names_; }
  const Names& names() const noexcept { return names_; }

  // Rooms: where a device lives ("Kitchen"). Unlike the names, a room is shared
  // by as many devices as the person likes.
  Rooms& rooms() noexcept { return rooms_; }
  const Rooms& rooms() const noexcept { return rooms_; }
  bool set_room(std::uint16_t entity_id, const char* room) noexcept {
    return rooms_.set_room(entity_id, room);
  }
  bool clear_room(std::uint16_t entity_id) noexcept { return rooms_.clear_room(entity_id); }
  const char* room_of(std::uint16_t entity_id) const noexcept {
    return rooms_.get_room(entity_id);
  }

  // Icons: what a device is for ("kettle", "garland"). A slug the app turns into
  // a picture; the hub only remembers the person's choice.
  Icons& icons() noexcept { return icons_; }
  const Icons& icons() const noexcept { return icons_; }
  bool set_icon(std::uint16_t entity_id, const char* icon) noexcept {
    return icons_.set_icon(entity_id, icon);
  }
  bool clear_icon(std::uint16_t entity_id) noexcept { return icons_.clear_icon(entity_id); }
  const char* icon_of(std::uint16_t entity_id) const noexcept {
    return icons_.get_icon(entity_id);
  }

  const char* name_of(std::uint16_t entity_id) const noexcept {
    return names_.get_name(entity_id);
  }

  // Names are unique, and a name outlives the entity that wore it so a re-paired device
  // gets it back (clear_chip keeps it). The two rules collide once a device is gone for
  // good: its name would block every later device from taking it, and nothing the person
  // can reach still carries that name. So a name held by an id this registry no longer
  // knows is handed over to whoever asks for it.
  bool set_name(std::uint16_t entity_id, const char* name) noexcept {
    std::uint16_t holder = 0;
    if (names_.get_id(name, holder) && holder != entity_id && find(holder) == nullptr) {
      names_.clear_name(holder);
    }
    return names_.set_name(entity_id, name);
  }

  bool clear_name(std::uint16_t entity_id) noexcept {
    return names_.clear_name(entity_id);
  }

  // Enumerate live entities by compacted index in [0, size()): returns the i-th
  // in-use entity, or nullptr if index is out of range. Lets callers (a console,
  // the future Matter bridge) list everything without exposing the storage.
  const Entity* entity_at(std::size_t index) const noexcept;

  // Resolve an attribute's declared value_type (needed to decode STATE/COMMAND).
  bool value_type_of(std::uint16_t entity_id, std::uint8_t attr_id,
                     hubproto::ValueType& out) const noexcept;

  // Store the latest state value of an attribute. Returns false if the entity or
  // attribute is unknown, or the value's type differs from the declared type.
  bool set_value(std::uint16_t entity_id, std::uint8_t attr_id,
                 const hubproto::Value& v) noexcept;

  // Read the latest state value. Returns false if unknown or not yet reported.
  bool get_value(std::uint16_t entity_id, std::uint8_t attr_id,
                 hubproto::Value& out) const noexcept;

  // Remove every entity owned by `chip_id` (boot_id resync). Returns the count.
  // Note: user-assigned entity names, rooms and icons are NOT cleared on chip resync.
  std::size_t clear_chip(std::uint8_t chip_id) noexcept;

  // Remove one entity. Returns true if it was there. Used when a device re-describes
  // itself with fewer endpoints (a Matter node we re-read): `clear_chip` would also drop the
  // values of the entities that stay, and `declare` resets `has_value` anyway.
  bool undeclare(std::uint16_t entity_id) noexcept;

 private:
  Entity* slot_for(std::uint16_t entity_id) noexcept;  // existing slot, or a free one

  Entity entities_[MaxEntities] = {};
  Names  names_{};
  Rooms  rooms_{};
  Icons  icons_{};
};

// ---- implementation -------------------------------------------------------

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
typename EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::Entity*
EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::slot_for(std::uint16_t entity_id) noexcept {
  for (auto& e : entities_) {
    if (e.in_use && e.entity_id == entity_id) return &e;
  }
  for (auto& e : entities_) {
    if (!e.in_use) return &e;
  }
  return nullptr;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
bool EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::declare(
    std::uint8_t chip_id, const hubproto::DeclareView& view) noexcept {
  if (view.attr_count > MaxAttrs) return false;
  Entity* e = slot_for(view.entity_id);
  if (e == nullptr) return false;

  e->entity_id = view.entity_id;
  e->chip_id = chip_id;
  e->device_type = view.device_type;
  e->attr_count = view.attr_count;
  for (std::uint8_t i = 0; i < view.attr_count; ++i) {
    hubproto::AttrDecl a = hubproto::declare_attr_at(view, i);
    e->attrs[i].attr_id = a.attr_id;
    e->attrs[i].value_type = a.value_type;
    e->attrs[i].flags = a.flags;
    e->attrs[i].has_value = false;
  }
  e->in_use = true;
  return true;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
bool EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::declare_virtual(
    std::uint8_t chip_id, std::uint16_t entity_id, hubproto::DeviceType device_type,
    const hubproto::AttrDecl* attrs, std::uint8_t count) noexcept {
  if (count > MaxAttrs) return false;
  Entity* e = slot_for(entity_id);
  if (e == nullptr) return false;

  e->entity_id = entity_id;
  e->chip_id = chip_id;
  e->device_type = device_type;
  e->attr_count = count;
  for (std::uint8_t i = 0; i < count; ++i) {
    e->attrs[i].attr_id = attrs[i].attr_id;
    e->attrs[i].value_type = attrs[i].value_type;
    e->attrs[i].flags = attrs[i].flags;
    e->attrs[i].has_value = false;
  }
  e->in_use = true;
  return true;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
std::size_t EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::size() const noexcept {
  std::size_t n = 0;
  for (const auto& e : entities_) {
    if (e.in_use) ++n;
  }
  return n;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
auto EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::find(std::uint16_t entity_id)
    const noexcept -> const Entity* {
  for (const auto& e : entities_) {
    if (e.in_use && e.entity_id == entity_id) return &e;
  }
  return nullptr;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
auto EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::entity_at(std::size_t index)
    const noexcept -> const Entity* {
  std::size_t n = 0;
  for (const auto& e : entities_) {
    if (!e.in_use) continue;
    if (n == index) return &e;
    ++n;
  }
  return nullptr;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
bool EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::value_type_of(
    std::uint16_t entity_id, std::uint8_t attr_id,
    hubproto::ValueType& out) const noexcept {
  const Entity* e = find(entity_id);
  if (e == nullptr) return false;
  for (std::uint8_t i = 0; i < e->attr_count; ++i) {
    if (e->attrs[i].attr_id == attr_id) {
      out = e->attrs[i].value_type;
      return true;
    }
  }
  return false;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
bool EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::set_value(
    std::uint16_t entity_id, std::uint8_t attr_id,
    const hubproto::Value& v) noexcept {
  for (auto& e : entities_) {
    if (!e.in_use || e.entity_id != entity_id) continue;
    for (std::uint8_t i = 0; i < e.attr_count; ++i) {
      if (e.attrs[i].attr_id != attr_id) continue;
      if (v.type != e.attrs[i].value_type) return false;  // type safety
      e.attrs[i].value = v;
      e.attrs[i].has_value = true;
      return true;
    }
    return false;  // entity found, attr not
  }
  return false;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
bool EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::get_value(
    std::uint16_t entity_id, std::uint8_t attr_id,
    hubproto::Value& out) const noexcept {
  const Entity* e = find(entity_id);
  if (e == nullptr) return false;
  for (std::uint8_t i = 0; i < e->attr_count; ++i) {
    if (e->attrs[i].attr_id == attr_id) {
      if (!e->attrs[i].has_value) return false;
      out = e->attrs[i].value;
      return true;
    }
  }
  return false;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
std::size_t EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::clear_chip(
    std::uint8_t chip_id) noexcept {
  std::size_t removed = 0;
  for (auto& e : entities_) {
    if (e.in_use && e.chip_id == chip_id) {
      e.in_use = false;
      ++removed;
    }
  }
  return removed;
}

template <std::size_t MaxEntities, std::size_t MaxAttrs, std::size_t MaxNameLen>
bool EntityRegistry<MaxEntities, MaxAttrs, MaxNameLen>::undeclare(
    std::uint16_t entity_id) noexcept {
  for (auto& e : entities_) {
    if (e.in_use && e.entity_id == entity_id) {
      e.in_use = false;
      return true;
    }
  }
  return false;
}

}  // namespace core
