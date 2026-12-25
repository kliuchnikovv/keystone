// ScheduleTable: fixed-capacity, allocation-free table of recurring time-of-day
// automations ("every day at 22:00 turn the plug off").
//
// The core stays clock-free: the caller passes the current LOCAL wall time (the
// brain gets it from localtime_r, so the timezone is already applied). A schedule
// fires at most once per local calendar day, within `max_late_min` minutes after
// its time (a brain that boots or syncs its clock a little late still runs it; one
// that was off for hours does not replay a stale action). The last-fired day is
// persisted so a reboot inside that window does not fire it a second time.
// A schedule can also be one-off: `once_day` (a civil_day_number) makes it fire on that date only, whatever
// the weekdays say, and then it removes itself. One whose date has passed unfired (the hub was off) is
// dropped silently the next day; take_pruned() tells the caller the table changed and needs saving.
// Not handled: a window that crosses midnight (23:58 + 10 min is not carried into
// the next day).
//
// Like a rule, a schedule carries a LIST of actions (each with its own delay), a
// name, an id from the shared IdSpace and a switch. Running the list is not this
// table's business: poll() hands the whole schedule to the callback.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/action_list.hpp"
#include "core/automation_id.hpp"
#include "core/civil_time.hpp"
#include "core/endian.hpp"
#include "core/sun.hpp"
#include "hubproto/payload.hpp"

namespace core {

// Weekday bitmask: bit n = weekday n (0 = Sunday).
inline constexpr std::uint8_t kEveryDay = 0x7F;
inline constexpr std::uint8_t kWeekdays = 0x3E;  // Mon..Fri
inline constexpr std::uint8_t kWeekend = 0x41;   // Sun, Sat

template <std::size_t MaxSchedules = 8>
class ScheduleTable {
 public:
  static constexpr std::uint16_t kMagic = 0x4353;  // 'SC'
  // v3 gives every schedule an id, a name, a switch and a list of actions, so
  // entries are variable length. v1 (16 bytes) and v2 (20 bytes) still load.
  static constexpr std::uint8_t  kVersion = 3;
  static constexpr std::size_t   kHeaderSize = 6;
  static constexpr std::size_t   kEntryWireSizeV1 = 16;
  static constexpr std::size_t   kEntryWireSizeV2 = 20;
  // Everything up to and including the action count; the actions follow it.
  static constexpr std::size_t   kEntryFixedV3 = 45;
  static constexpr std::size_t   kMaxSerializedSize =
      kHeaderSize + MaxSchedules * (kEntryFixedV3 + kMaxActions * kActionWireSize);
  static constexpr int           kDefaultMaxLateMin = 10;
  static constexpr std::int32_t  kNeverFired = -1;

  struct Schedule {
    bool            active = false;
    std::uint8_t    id = 0;
    char            name[kAutomationNameCap] = {};
    bool            enabled = true;
    ActionList      actions{};
    std::uint16_t   minute_of_day = 0;  // a time point (core/sun.hpp): a local minute 0..1439, or sun-relative
    std::uint8_t    weekdays = kEveryDay;
    std::int32_t    last_fired_day = kNeverFired;  // civil_day_number
    std::int32_t    once_day = 0;  // 0 = recurring; else the one civil_day_number it runs on, then it is gone
  };

  using FireCallback = void (*)(void* ctx, std::size_t slot, const Schedule& s);

  // Add a schedule at a time point: a fixed minute or relative to sunrise/sunset ("sunset+30").
  // A sun-relative schedule fires only on days the sun's time is known (a location is set, and the
  // sun rises and sets that day) and the offset time falls inside the day.
  // `once_day` != 0 makes it a one-off on that date (`weekdays` is then ignored).
  // Returns the slot (0..MaxSchedules-1), or -1 if the table is full or the
  // arguments are out of range.
  // `id` 0 lets the table number it from its own counter; the brain passes a
  // number from the space shared with the rules and the timers instead.
  int add_point(const ActionList& actions, std::uint16_t point,
                std::uint8_t weekdays = kEveryDay, std::int32_t once_day = 0,
                std::uint8_t id = 0, const char* name = nullptr, bool enabled = true) noexcept {
    if (!valid_point(point) || (weekdays & kEveryDay) == 0 || once_day < 0) return -1;
    if (actions.count == 0) return -1;
    for (std::size_t i = 0; i < MaxSchedules; ++i) {
      if (items_[i].active) continue;
      Schedule& s = items_[i];
      s = Schedule{};
      s.active = true;
      s.id = id != 0 ? id : next_id();
      if (id > id_counter_) id_counter_ = id;
      s.enabled = enabled;
      if (name != nullptr) {
        std::size_t k = 0;
        while (name[k] != '\0' && k < kAutomationNameCap - 1) ++k;
        std::memcpy(s.name, name, k);
      }
      s.actions = actions;
      s.minute_of_day = point;
      s.weekdays = static_cast<std::uint8_t>(weekdays & kEveryDay);
      s.once_day = once_day;
      return static_cast<int>(i);
    }
    return -1;
  }

  // One-step sugar, for a schedule that does a single thing at once.
  int add_point(std::uint16_t entity_id, std::uint8_t attr_id, const hubproto::Value& value,
                std::uint16_t point, std::uint8_t weekdays = kEveryDay,
                std::int32_t once_day = 0) noexcept {
    return add_point(one_action(entity_id, attr_id, value), point, weekdays, once_day);
  }

  int add(std::uint16_t entity_id, std::uint8_t attr_id, const hubproto::Value& value,
          int hour, int minute, std::uint8_t weekdays = kEveryDay) noexcept {
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return -1;
    return add_point(one_action(entity_id, attr_id, value),
                     static_cast<std::uint16_t>(hour * 60 + minute), weekdays);
  }

  bool remove(std::size_t slot) noexcept {
    if (slot >= MaxSchedules || !items_[slot].active) return false;
    items_[slot].active = false;
    return true;
  }

  void clear() noexcept {
    for (auto& s : items_) s.active = false;
  }

  const Schedule* get(std::size_t slot) const noexcept {
    return (slot < MaxSchedules && items_[slot].active) ? &items_[slot] : nullptr;
  }

  // ---- addressed by id, not by slot ----------------------------------------
  const Schedule* find_by_id(std::uint8_t id) const noexcept {
    if (id == 0) return nullptr;
    for (const auto& s : items_) {
      if (s.active && s.id == id) return &s;
    }
    return nullptr;
  }

  // Edit in place. The slot keeps last_fired_day, so editing a schedule at 22:05
  // does not make the 22:00 it already ran fire a second time inside the late
  // window; a new one-off date clears it, since that is a different day's job.
  bool replace_by_id(std::uint8_t id, const Schedule& s) noexcept {
    if (id == 0 || s.actions.count == 0) return false;
    if (!valid_point(s.minute_of_day) || (s.weekdays & kEveryDay) == 0 || s.once_day < 0) return false;
    for (auto& cur : items_) {
      if (!cur.active || cur.id != id) continue;
      const std::int32_t fired = cur.last_fired_day;
      const std::int32_t was_once = cur.once_day;
      cur = s;
      cur.active = true;
      cur.id = id;
      cur.last_fired_day = (s.once_day != 0 && s.once_day != was_once) ? kNeverFired : fired;
      cur.name[kAutomationNameCap - 1] = '\0';
      return true;
    }
    return false;
  }

  bool remove_by_id(std::uint8_t id) noexcept {
    if (id == 0) return false;
    for (auto& s : items_) {
      if (s.active && s.id == id) {
        s.active = false;
        return true;
      }
    }
    return false;
  }

  bool enable(std::uint8_t id, bool on) noexcept {
    for (auto& s : items_) {
      if (s.active && s.id == id && id != 0) {
        s.enabled = on;
        return true;
      }
    }
    return false;
  }

  bool rename(std::uint8_t id, const char* name) noexcept {
    for (auto& s : items_) {
      if (!s.active || s.id != id || id == 0) continue;
      std::memset(s.name, 0, sizeof(s.name));
      if (name != nullptr) {
        std::size_t n = 0;
        while (name[n] != '\0' && n < kAutomationNameCap - 1) ++n;
        std::memcpy(s.name, name, n);
      }
      return true;
    }
    return false;
  }

  std::uint8_t id_counter() const noexcept { return id_counter_; }
  void set_id_counter(std::uint8_t v) noexcept { id_counter_ = v; }

  static constexpr std::size_t capacity() noexcept { return MaxSchedules; }

  std::size_t active_count() const noexcept {
    std::size_t n = 0;
    for (const auto& s : items_) if (s.active) ++n;
    return n;
  }

  // Fire every schedule that is due at `now`. Returns how many fired. `sun` is today's sunrise and
  // sunset (nullptr if unknown): sun-relative schedules wait for it and never fire without it.
  std::size_t poll(const LocalTime& now, FireCallback cb, void* ctx,
                   int max_late_min = kDefaultMaxLateMin, const SunTimes* sun = nullptr) noexcept {
    if (now.weekday < 0 || now.weekday > 6) return 0;
    const std::int32_t today = civil_day_number(now.year, now.month, now.day);
    const int minute_now = now.hour * 60 + now.minute;
    std::size_t fired = 0;
    for (std::size_t i = 0; i < MaxSchedules; ++i) {
      Schedule& s = items_[i];
      if (!s.active) continue;
      if (s.once_day != 0) {
        if (today > s.once_day) {  // its day went by without it running (hub off, clock unsynced): forget it
          s.active = false;
          pruned_ = true;
          continue;
        }
        if (today != s.once_day) continue;
      } else if ((s.weekdays & (1u << now.weekday)) == 0) {
        continue;
      }
      // A schedule the person switched off keeps its place and its bookkeeping.
      if (!s.enabled) continue;
      if (s.last_fired_day == today) continue;
      int due = 0;
      if (!point_minute(s.minute_of_day, sun, due)) continue;
      if (due < 0 || due >= 24 * 60) continue;  // a sun offset that leaves the day: skipped today
      const int late = minute_now - due;
      if (late < 0 || late > max_late_min) continue;
      s.last_fired_day = today;
      ++fired;
      if (cb != nullptr) cb(ctx, i, s);
      if (s.once_day != 0) s.active = false;  // a one-off has done its job
    }
    return fired;
  }

  // True once after poll() dropped an expired one-off: the stored table changed without anything firing.
  bool take_pruned() noexcept {
    const bool p = pruned_;
    pruned_ = false;
    return p;
  }

  // ---- persistence ---------------------------------------------------------
  // v3 entry: minute u16, weekdays u8, last_fired_day i32, once_day i32, id u8,
  //           enabled u8, name[31], count u8, count x action.
  static std::size_t entry_size(const Schedule& s) noexcept {
    return kEntryFixedV3 + static_cast<std::size_t>(s.actions.count) * kActionWireSize;
  }

  std::size_t serialized_size() const noexcept {
    std::size_t n = kHeaderSize;
    for (const auto& s : items_) {
      if (s.active) n += entry_size(s);
    }
    return n;
  }

  // Returns bytes written, or 0 if `cap` is too small.
  std::size_t save(void* out, std::size_t cap) const noexcept {
    if (out == nullptr || cap < serialized_size()) return 0;
    auto* p = static_cast<std::uint8_t*>(out);
    detail::put_u16_le(p, kMagic);
    p[2] = kVersion;
    p[3] = id_counter_;
    detail::put_u16_le(p + 4, static_cast<std::uint16_t>(active_count()));
    std::size_t off = kHeaderSize;
    for (const auto& s : items_) {
      if (!s.active) continue;
      detail::put_u16_le(p + off, s.minute_of_day);
      p[off + 2] = s.weekdays;
      detail::put_u32_le(p + off + 3, static_cast<std::uint32_t>(s.last_fired_day));
      detail::put_u32_le(p + off + 7, static_cast<std::uint32_t>(s.once_day));
      p[off + 11] = s.id;
      p[off + 12] = s.enabled ? 1 : 0;
      std::memcpy(p + off + 13, s.name, kAutomationNameCap);
      p[off + 13 + kAutomationNameCap - 1] = 0;
      p[off + 44] = s.actions.count;
      for (std::uint8_t k = 0; k < s.actions.count; ++k) {
        put_action(p + off + kEntryFixedV3 + static_cast<std::size_t>(k) * kActionWireSize,
                   s.actions.items[k]);
      }
      off += entry_size(s);
    }
    return off;
  }

  // Replace all schedules with those in the buffer. All-or-nothing: a corrupt or
  // oversized buffer changes nothing and returns false. `ids`, when given, is the
  // space shared with the other automation tables.
  bool load(const void* in, std::size_t len, IdSpace* ids = nullptr) noexcept {
    if (in == nullptr || len < kHeaderSize) return false;
    const auto* p = static_cast<const std::uint8_t*>(in);
    const std::uint8_t ver = p[2];
    if (detail::get_u16_le(p) != kMagic || (ver != 1 && ver != 2 && ver != 3)) return false;
    const std::size_t n = detail::get_u16_le(p + 4);
    if (n > MaxSchedules) return false;

    std::uint8_t next = ids != nullptr ? ids->last() : id_counter_;
    if (ver == 3 && p[3] > next) next = p[3];

    // Two passes rather than a staging array: eight Schedules is 1.4 KB of stack, and
    // `load` runs from the brain's 8 KB main task. The first pass only answers "is the
    // whole blob good?" — which is what all-or-nothing needs — and nothing is touched
    // until it says yes.
    {
      Schedule scratch;
      std::size_t probe_off = kHeaderSize;
      std::uint8_t probe_next = next;
      for (std::size_t i = 0; i < n; ++i) {
        if (!parse_entry(p, len, probe_off, ver, probe_next, scratch)) return false;
      }
    }

    clear();
    std::size_t off = kHeaderSize;
    for (std::size_t i = 0; i < n; ++i) {
      // Cannot fail: the first pass read the same bytes with the same rules.
      if (!parse_entry(p, len, off, ver, next, items_[i])) return false;
    }
    id_counter_ = next;
    if (ids != nullptr) ids->observe(next);
    return true;
  }

 private:
  // One stored schedule, from `p + off`, advancing `off` and raising `next` past any id
  // it carries. False means the blob is bad from here on.
  bool parse_entry(const std::uint8_t* p, std::size_t len, std::size_t& off, std::uint8_t ver,
                   std::uint8_t& next, Schedule& s) const noexcept {
    s = Schedule{};
    if (ver != 3) {
      const std::size_t entry = ver == 1 ? kEntryWireSizeV1 : kEntryWireSizeV2;
      if (len < off + entry) return false;
      const std::uint8_t* e = p + off;
      const auto vt = static_cast<hubproto::ValueType>(e[3]);
      if (hubproto::value_size(vt) == 0 || e[4] != hubproto::value_size(vt)) return false;
      const std::uint16_t minute = detail::get_u16_le(e + 9);
      if (!valid_point(minute) || (e[11] & kEveryDay) == 0) return false;
      hubproto::Value v{};
      v.type = vt;
      v.len = e[4];
      std::memcpy(v.raw, e + 5, 4);
      s.active = true;
      s.actions = one_action(detail::get_u16_le(e), e[2], v);
      s.minute_of_day = minute;
      s.weekdays = static_cast<std::uint8_t>(e[11] & kEveryDay);
      s.last_fired_day = static_cast<std::int32_t>(detail::get_u32_le(e + 12));
      if (ver == 2) {
        s.once_day = static_cast<std::int32_t>(detail::get_u32_le(e + 16));
        if (s.once_day < 0) return false;
      }
      s.enabled = true;
      next = static_cast<std::uint8_t>(next + 1);
      if (next == 0) next = 1;
      s.id = next;
      off += entry;
      return true;
    }
    if (len < off + kEntryFixedV3) return false;
    const std::uint8_t* e = p + off;
    const std::uint16_t minute = detail::get_u16_le(e);
    if (!valid_point(minute) || (e[2] & kEveryDay) == 0) return false;
    s.active = true;
    s.minute_of_day = minute;
    s.weekdays = static_cast<std::uint8_t>(e[2] & kEveryDay);
    s.last_fired_day = static_cast<std::int32_t>(detail::get_u32_le(e + 3));
    s.once_day = static_cast<std::int32_t>(detail::get_u32_le(e + 7));
    if (s.once_day < 0) return false;
    s.id = e[11];
    if (e[12] > 1) return false;
    s.enabled = e[12] == 1;
    std::memcpy(s.name, e + 13, kAutomationNameCap);
    s.name[kAutomationNameCap - 1] = '\0';
    const std::uint8_t cnt = e[44];
    if (cnt == 0 || cnt > kMaxActions) return false;
    if (len < off + kEntryFixedV3 + static_cast<std::size_t>(cnt) * kActionWireSize) return false;
    for (std::uint8_t k = 0; k < cnt; ++k) {
      Action a{};
      if (!get_action(e + kEntryFixedV3 + static_cast<std::size_t>(k) * kActionWireSize, a)) return false;
      s.actions.add(a);
    }
    if (s.id > next) next = s.id;
    off += entry_size(s);
    return true;
  }

  std::uint8_t next_id() noexcept {
    id_counter_ = static_cast<std::uint8_t>(id_counter_ + 1);
    if (id_counter_ == 0) id_counter_ = 1;
    return id_counter_;
  }

  Schedule items_[MaxSchedules] = {};
  bool pruned_ = false;
  std::uint8_t id_counter_ = 0;
};

}  // namespace core
