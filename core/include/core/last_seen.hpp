// LastSeen: when did this sensor last observe activity?
//
// A derived, RAM-only attribute of the hub. Every "active" STATE (someone passed
// in front of a motion sensor, a button was pressed, a door moved) resets the
// counter; nothing else does, so a power meter's keepalive does not mask a
// quiet room. A rule can then ask "was this entity last seen more than N
// seconds ago" (CmpOp::LastSeenGt in core/rule_engine.hpp).
//
// After a brain reboot the table starts empty; a rule "> 10 min" only fires 10
// minutes after boot, which is honest — the hub really has not seen anything.
//
// What counts as "active" for each device type is decided by `is_activity()`.
// The caller is expected to call `observe(entity, now_s)` only when
// `is_activity(device_type, attr, value)` returns true.
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

#include "hubproto/attrs.hpp"
#include "hubproto/payload.hpp"

namespace core {

// Which (device_type, attr, value) tuples reset last_seen.
// Default policy (SPEC §6.1 attribute ids):
//   - Occupancy entity, attr kOccupied == true (someone there)   -> activity
//   - Button entity, attr kEvent != 0 (edge of a press)          -> activity
//   - Contact entity, attr kContact (any value)                  -> activity
//
// A sensor telling us "nobody there" (kOccupied == false) is NOT activity —
// that is the state we are trying to detect, not something to reset on.
inline bool is_activity(hubproto::DeviceType dev, std::uint8_t attr,
                        const hubproto::Value& value) noexcept {
  switch (dev) {
    case hubproto::DeviceType::Occupancy:
      if (attr != hubproto::attr::kOccupied) return false;
      if (value.type != hubproto::ValueType::Bool || value.len != 1) return false;
      return value.raw[0] != 0;
    case hubproto::DeviceType::Button:
      if (attr != hubproto::attr::kEvent) return false;
      if (value.type != hubproto::ValueType::Enum8 || value.len != 1) return false;
      return value.raw[0] != 0;  // the edge; kIdle (0) is the return
    case hubproto::DeviceType::Contact:
      if (attr != hubproto::attr::kContact) return false;
      return value.type == hubproto::ValueType::Bool && value.len == 1;
    default:
      return false;
  }
}

// Fixed-capacity, RAM-only. A household has a handful of presence sensors; 32
// is plenty and avoids a heap on the embedded side. When the table is full and
// a new entity is observed, the oldest row is evicted (its age becomes
// kNever) so an active sensor can always be tracked.
template <std::size_t Cap = 32>
class LastSeenT {
 public:
  static constexpr std::uint32_t kNever = std::numeric_limits<std::uint32_t>::max();
  static constexpr std::size_t   kCapacity = Cap;

  // Record that `entity` was seen at `now_s` (seconds, hub uptime or wall).
  // Returns true if a new row was allocated or an existing one updated.
  bool observe(std::uint16_t entity, std::uint32_t now_s) noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (rows_[i].entity == entity) {
        rows_[i].last_s = now_s;
        return true;
      }
    }
    if (count_ < Cap) {
      rows_[count_++] = {entity, now_s};
      return true;
    }
    // Full: evict the row with the smallest `last_s`.
    std::size_t oldest = 0;
    for (std::size_t i = 1; i < Cap; ++i) {
      if (rows_[i].last_s < rows_[oldest].last_s) oldest = i;
    }
    rows_[oldest] = {entity, now_s};
    return true;
  }

  // Seconds since `entity` was last seen; kNever if there is no record. When
  // `now_s` is before the stored time (clock went backwards), returns 0.
  std::uint32_t age(std::uint16_t entity, std::uint32_t now_s) const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (rows_[i].entity == entity) {
        return now_s >= rows_[i].last_s ? now_s - rows_[i].last_s : 0u;
      }
    }
    return kNever;
  }

  // Drop the record for `entity`, if any. Used on unpair.
  void forget(std::uint16_t entity) noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
      if (rows_[i].entity == entity) {
        rows_[i] = rows_[--count_];
        return;
      }
    }
  }

  // Forget every record (e.g. on factory reset).
  void clear() noexcept { count_ = 0; }

  std::size_t size() const noexcept { return count_; }

 private:
  struct Row {
    std::uint16_t entity;
    std::uint32_t last_s;
  };
  Row         rows_[Cap] = {};
  std::size_t count_ = 0;
};

using LastSeen = LastSeenT<>;

}  // namespace core
