// TimerTable: the hub's pending actions — every step an automation has asked for
// but not yet taken.
//
// A row is one Action waiting for its moment, tagged with the `owner` (the id of
// the automation that armed it), so a rule that fires again can take back what it
// asked for last time, and so editing or deleting an automation takes its pending
// steps with it. A row is `visible` when it IS the automation — a timer the
// person made ("in 30 minutes, off"), which the app draws as a card with a
// countdown; a rule's or schedule's delayed step is invisible, it belongs to the
// automation that armed it.
//
// Supports relative (monotonic ms) and absolute wall-clock (epoch seconds)
// deadlines. Persistable to NVS/disk so pending actions survive reboots
// (SPEC / backlog §4): what is stored is the REMAINING delay, never an absolute
// monotonic anchor, because monotonic time restarts with the hub.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/action_list.hpp"
#include "core/automation_id.hpp"
#include "core/endian.hpp"
#include "hubproto/payload.hpp"

namespace core {

// One action waiting for its moment. At namespace scope, not nested in the
// table, so a callback can serve tables of any capacity.
struct PendingAction {
  bool          active = false;
  std::uint8_t  owner = 0;     // id of the automation that armed it; 0 = none
  bool          visible = false;  // true = this row IS a timer the person made
  char          name[kAutomationNameCap] = {};  // only meaningful when visible
  Action        action{};
  std::uint32_t when_monotonic_ms = 0;
  std::uint64_t deadline_epoch_s = 0;
  bool          has_wall_deadline = false;
};

// Eight was enough while a timer was one action; a home with sixteen rules, each
// with a few delayed steps, needs more room than that.
template <std::size_t MaxTimers = 32>
class TimerTable {
 public:
  static constexpr std::uint16_t kMagic = 0x544D;  // 'TM'
  // v2: the u32 at entry offset 18 holds the REMAINING delay in ms (monotonic
  // time restarts across reboots, so persisting an absolute anchor — as v1 did
  // — made every timer fire ~1s after a restore, or get lost).
  // v3 adds the owner, the visible flag, the name, and stores the action as an
  // Action (so it carries its own delay). v2 rows load as visible, unowned ones.
  static constexpr std::uint8_t  kVersion = 3;
  static constexpr std::size_t   kHeaderSize = 6;
  static constexpr std::size_t   kEntryWireSizeV2 = 22;
  static constexpr std::size_t   kEntryWireSize = 59;
  static constexpr std::size_t   kMaxSerializedSize = kHeaderSize + MaxTimers * kEntryWireSize;

  // Maximum age (in seconds) of an expired timer on boot that we still apply.
  // Beyond this threshold, an overdue timer is considered stale and dropped.
  static constexpr std::uint64_t kDefaultMaxOverdueSeconds = 600;  // 10 minutes

  using Timer = PendingAction;

  using FireCallback = void (*)(void* ctx, std::size_t slot, const Timer& t);

  // Arm one action. The delay comes from the action itself. Returns the slot, or
  // -1 if the table is full — the caller must say so, not drop it in silence.
  int arm(std::uint8_t owner, bool visible, const char* name, const Action& action,
          std::uint32_t now_monotonic_ms, std::uint64_t now_epoch_s = 0) noexcept {
    int slot = -1;
    for (std::size_t i = 0; i < MaxTimers; ++i) {
      if (!timers_[i].active) {
        slot = static_cast<int>(i);
        break;
      }
    }
    if (slot < 0) return -1;

    const std::uint32_t delay_ms = action.delay_s * 1000u;
    Timer& tm = timers_[static_cast<std::size_t>(slot)];
    tm = Timer{};
    tm.active = true;
    tm.owner = owner;
    tm.visible = visible;
    if (name != nullptr) {
      std::size_t n = 0;
      while (name[n] != '\0' && n < kAutomationNameCap - 1) ++n;
      std::memcpy(tm.name, name, n);
    }
    tm.action = action;
    tm.when_monotonic_ms = now_monotonic_ms + delay_ms;
    if (now_epoch_s > 0) {
      tm.has_wall_deadline = true;
      tm.deadline_epoch_s = now_epoch_s + static_cast<std::uint64_t>(action.delay_s);
    } else {
      tm.has_wall_deadline = false;
      tm.deadline_epoch_s = 0;
    }
    return slot;
  }

  // One-step sugar: a visible, unowned timer, the shape this table used to have.
  int schedule(std::uint16_t entity_id, std::uint8_t attr_id,
               const hubproto::Value& val, std::uint32_t delay_ms,
               std::uint32_t now_monotonic_ms, std::uint64_t now_epoch_s = 0) noexcept {
    Action a{};
    a.entity = entity_id;
    a.attr = attr_id;
    a.value = val;
    a.delay_s = (delay_ms + 999) / 1000;
    return arm(0, true, nullptr, a, now_monotonic_ms, now_epoch_s);
  }

  // Take back everything an automation is still waiting on. Returns how many
  // rows went. Owner 0 means "nobody": it matches nothing, so a rule that was
  // never numbered cannot sweep away the person's own timers.
  std::size_t cancel_owner(std::uint8_t owner) noexcept {
    if (owner == 0) return 0;
    std::size_t n = 0;
    for (auto& tm : timers_) {
      if (tm.active && tm.owner == owner) {
        tm.active = false;
        ++n;
      }
    }
    return n;
  }

  bool has_owner(std::uint8_t owner) const noexcept {
    if (owner == 0) return false;
    for (const auto& tm : timers_) {
      if (tm.active && tm.owner == owner) return true;
    }
    return false;
  }

  // Cancel timer at slot. Returns true if it was active.
  bool cancel(std::size_t slot) noexcept {
    if (slot >= MaxTimers || !timers_[slot].active) return false;
    timers_[slot].active = false;
    return true;
  }

  // Clear all timers.
  void clear() noexcept {
    for (auto& tm : timers_) tm.active = false;
  }

  // Read timer at slot. Returns nullptr if out of range or not active.
  const Timer* get(std::size_t slot) const noexcept {
    if (slot >= MaxTimers || !timers_[slot].active) return nullptr;
    return &timers_[slot];
  }

  // Number of active timers.
  static constexpr std::size_t capacity() noexcept { return MaxTimers; }

  // A blob written before automations had numbers leaves its rows with no owner.
  // Such a row can be neither shown as an automation nor cancelled, so each one is
  // given a number of its own at load. Returns how many were adopted.
  std::size_t adopt_unowned(std::uint8_t (*next)(void*), void* ctx) noexcept {
    if (next == nullptr) return 0;
    std::size_t n = 0;
    for (std::size_t i = 0; i < MaxTimers; ++i) {
      if (!timers_[i].active || timers_[i].owner != 0) continue;
      timers_[i].owner = next(ctx);
      timers_[i].visible = true;
      ++n;
    }
    return n;
  }

  // How many rows this automation still holds. An edit needs to know before it
  // takes anything away: a replacement that cannot fit must leave the old one alone.
  std::size_t count_owner(std::uint8_t owner) const noexcept {
    if (owner == 0) return 0;
    std::size_t n = 0;
    for (std::size_t i = 0; i < MaxTimers; ++i) {
      if (timers_[i].active && timers_[i].owner == owner) ++n;
    }
    return n;
  }

  std::size_t active_count() const noexcept {
    std::size_t count = 0;
    for (const auto& tm : timers_) {
      if (tm.active) ++count;
    }
    return count;
  }

  // Called when wall-clock time becomes known / synchronized (e.g. SNTP sync).
  // Backfills missing wall-clock deadlines and re-anchors pending timers to the
  // absolute deadline. A deadline overdue beyond `max_overdue_s` (e.g. the hub
  // was powered off past it) is dropped as stale.
  void on_clock_synced(std::uint64_t now_epoch_s, std::uint32_t now_monotonic_ms,
                       std::uint64_t max_overdue_s = kDefaultMaxOverdueSeconds) noexcept {
    if (now_epoch_s == 0) return;
    for (auto& tm : timers_) {
      if (!tm.active) continue;
      if (!tm.has_wall_deadline) {
        // Compute how many ms remain
        std::int32_t rem_ms = static_cast<std::int32_t>(tm.when_monotonic_ms - now_monotonic_ms);
        if (rem_ms < 0) rem_ms = 0;
        tm.has_wall_deadline = true;
        tm.deadline_epoch_s = now_epoch_s + static_cast<std::uint64_t>((static_cast<std::uint32_t>(rem_ms) + 999) / 1000);
      } else {
        // Re-align monotonic deadline with absolute wall-clock deadline
        if (tm.deadline_epoch_s > now_epoch_s) {
          std::uint64_t rem_s = tm.deadline_epoch_s - now_epoch_s;
          tm.when_monotonic_ms = now_monotonic_ms + static_cast<std::uint32_t>(rem_s * 1000);
        } else if (now_epoch_s - tm.deadline_epoch_s > max_overdue_s) {
          // Deadline passed long ago (e.g. the hub was off): stale, drop it.
          tm.active = false;
        } else {
          // Already due
          tm.when_monotonic_ms = now_monotonic_ms;
        }
      }
    }
  }

  // Poll for due timers and invoke `cb` for each. Returns count of fired timers.
  std::size_t poll(std::uint32_t now_monotonic_ms, std::uint64_t now_epoch_s,
                   FireCallback cb, void* ctx) noexcept {
    std::size_t fired = 0;
    for (std::size_t i = 0; i < MaxTimers; ++i) {
      Timer& tm = timers_[i];
      if (!tm.active) continue;

      bool due = false;
      if (tm.has_wall_deadline && now_epoch_s > 0) {
        due = (now_epoch_s >= tm.deadline_epoch_s);
      } else {
        // Relative evaluation: either a relative timer, or an absolute one
        // whose clock isn't known yet — in both cases `when_monotonic_ms`
        // holds a valid remaining-delay anchor (fresh after load()).
        due = (static_cast<std::int32_t>(now_monotonic_ms - tm.when_monotonic_ms) >= 0);
      }

      if (due) {
        tm.active = false;
        ++fired;
        if (cb) {
          const Timer fired_row = tm;  // the slot is free again; hand out a copy
          cb(ctx, i, fired_row);
        }
      }
    }
    return fired;
  }

  // Serialized size needed for current active timers.
  std::size_t serialized_size() const noexcept {
    return kHeaderSize + active_count() * kEntryWireSize;
  }

  // Save active timers to buffer. Returns bytes written, or 0 on error.
  // `now_monotonic_ms` is needed to persist each timer's REMAINING delay —
  // the absolute monotonic anchor is meaningless after a reboot.
  std::size_t save(void* out_buf, std::size_t out_cap,
                   std::uint32_t now_monotonic_ms) const noexcept {
    if (!out_buf) return 0;
    const std::size_t needed = serialized_size();
    if (out_cap < needed) return 0;

    auto* p = static_cast<std::uint8_t*>(out_buf);
    detail::put_u16_le(p + 0, kMagic);
    p[2] = kVersion;
    p[3] = 0;  // reserved
    detail::put_u16_le(p + 4, static_cast<std::uint16_t>(active_count()));

    std::size_t off = kHeaderSize;
    for (const auto& tm : timers_) {
      if (!tm.active) continue;
      p[off] = tm.owner;
      p[off + 1] = tm.visible ? 1 : 0;
      std::memcpy(p + off + 2, tm.name, kAutomationNameCap);
      p[off + 2 + kAutomationNameCap - 1] = 0;
      put_action(p + off + 33, tm.action);
      p[off + 46] = tm.has_wall_deadline ? 0x01 : 0x00;
      detail::put_u64_le(p + off + 47, tm.deadline_epoch_s);
      const std::int32_t rem_ms =
          static_cast<std::int32_t>(tm.when_monotonic_ms - now_monotonic_ms);
      detail::put_u32_le(p + off + 55,
                         rem_ms > 0 ? static_cast<std::uint32_t>(rem_ms) : 0u);
      off += kEntryWireSize;
    }
    return needed;
  }

  // Load timers from buffer across reboot.
  // Re-anchors active timers to `now_monotonic_ms` and `now_epoch_s`.
  // Drops timers overdue by more than `max_overdue_s`.
  bool load(const void* in_buf, std::size_t in_len,
            std::uint32_t now_monotonic_ms, std::uint64_t now_epoch_s = 0,
            std::uint64_t max_overdue_s = kDefaultMaxOverdueSeconds) noexcept {
    if (!in_buf || in_len < kHeaderSize) return false;
    const auto* p = static_cast<const std::uint8_t*>(in_buf);

    if (detail::get_u16_le(p + 0) != kMagic) return false;
    const std::uint8_t ver = p[2];
    if (ver != 2 && ver != kVersion) return false;
    const std::size_t entry = ver == 2 ? kEntryWireSizeV2 : kEntryWireSize;

    const std::uint16_t num_entries = detail::get_u16_le(p + 4);
    const std::size_t expected = kHeaderSize + static_cast<std::size_t>(num_entries) * entry;
    if (in_len < expected) return false;

    clear();
    std::size_t off = kHeaderSize;
    std::size_t slot = 0;
    for (std::size_t i = 0; i < num_entries && slot < MaxTimers; ++i) {
      Timer row{};
      bool has_wall = false;
      std::uint64_t deadline_epoch_s = 0;
      std::uint32_t remaining_ms = 0;
      if (ver == 2) {
        // A timer stored by older firmware: it IS the automation, so it is
        // visible, and what it has left to wait becomes its action's delay.
        const auto v_type = static_cast<hubproto::ValueType>(p[off + 3]);
        if (hubproto::value_size(v_type) == 0 || p[off + 4] != hubproto::value_size(v_type)) return false;
        row.visible = true;
        row.owner = 0;
        row.action.entity = detail::get_u16_le(p + off);
        row.action.attr = p[off + 2];
        row.action.value.type = v_type;
        row.action.value.len = p[off + 4];
        std::memcpy(row.action.value.raw, p + off + 5, 4);
        has_wall = (p[off + 9] & 0x01) != 0;
        deadline_epoch_s = detail::get_u64_le(p + off + 10);
        remaining_ms = detail::get_u32_le(p + off + 18);
        row.action.delay_s = (remaining_ms + 999) / 1000;
      } else {
        row.owner = p[off];
        if (p[off + 1] > 1) return false;
        row.visible = p[off + 1] == 1;
        std::memcpy(row.name, p + off + 2, kAutomationNameCap);
        row.name[kAutomationNameCap - 1] = '\0';
        if (!get_action(p + off + 33, row.action)) return false;
        has_wall = (p[off + 46] & 0x01) != 0;
        deadline_epoch_s = detail::get_u64_le(p + off + 47);
        remaining_ms = detail::get_u32_le(p + off + 55);
      }
      off += entry;

      Timer& tm = timers_[slot];
      tm = row;
      tm.has_wall_deadline = has_wall;
      tm.deadline_epoch_s = deadline_epoch_s;

      if (has_wall && now_epoch_s > 0) {
        if (now_epoch_s >= deadline_epoch_s) {
          // Already expired. Check if too stale
          const std::uint64_t overdue = now_epoch_s - deadline_epoch_s;
          if (overdue > max_overdue_s) {
            // Drop stale timer
            continue;
          }
          // Expired recently: mark due immediately
          tm.when_monotonic_ms = now_monotonic_ms;
        } else {
          // Future deadline
          const std::uint64_t rem_s = deadline_epoch_s - now_epoch_s;
          tm.when_monotonic_ms = now_monotonic_ms + static_cast<std::uint32_t>(rem_s * 1000);
        }
      } else {
        // Either no wall clock yet, or a relative timer: re-arm the stored
        // remaining delay against this boot's monotonic time. (v1 ignored the
        // stored value and used now+1000ms, firing timers a second after boot.)
        tm.when_monotonic_ms = now_monotonic_ms + remaining_ms;
      }

      tm.active = true;
      ++slot;
    }
    return true;
  }

 private:
  Timer timers_[MaxTimers] = {};
};

}  // namespace core
