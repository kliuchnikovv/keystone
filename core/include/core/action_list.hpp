// Action / ActionList: what an automation does when it fires (SPEC §7).
//
// An automation — a rule, a schedule or a timer — carries a list of actions
// instead of a single one, and every action carries its own delay. That is what
// lets one automation turn three plugs off at once, and what lets "the heater
// off half an hour after it comes on" be a rule rather than a second thing the
// person has to build.
//
// An action targets a device attribute, or one of the two reserved targets:
// kSceneTarget (scene_table.hpp), where `attr` is the scene's id, and
// kGroupTarget (group_table.hpp), where `attr` is the group's id and the value
// says on / off / toggle. The list is portable, fixed-capacity and
// allocation-free; what an action MEANS is decided by ActionRunner, not here.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/endian.hpp"
#include "hubproto/payload.hpp"

namespace core {

// At most eight steps in one automation: more than that is a program, and the
// blob each automation is stored in has to stay small (NVS on the hub is 24 KB).
inline constexpr std::size_t kMaxActions = 8;

// entity u16 LE | attr u8 | value (type u8, len u8, raw[4]) | delay_s u32 LE
inline constexpr std::size_t kActionWireSize = 13;

// Seven days, the same ceiling the old one-shot timer had.
inline constexpr std::uint32_t kMaxActionDelayS = 7u * 24 * 3600;

struct Action {
  std::uint16_t   entity = 0;   // a device, or kSceneTarget / kGroupTarget
  std::uint8_t    attr = 0;     // attribute id; a scene id; a group id
  hubproto::Value value{};
  std::uint32_t   delay_s = 0;  // 0 = at once
};

struct ActionList {
  std::uint8_t count = 0;
  Action       items[kMaxActions]{};

  bool add(const Action& a) noexcept {
    if (count >= kMaxActions) return false;
    items[count++] = a;
    return true;
  }

  // The one step of a single-step automation. Reading it on an empty list gives
  // the zeroed slot; writing through it makes the list one step long.
  Action& first() noexcept {
    if (count == 0) count = 1;
    return items[0];
  }
  const Action& first() const noexcept { return items[0]; }
};

inline ActionList one_action(std::uint16_t entity, std::uint8_t attr,
                             const hubproto::Value& v,
                             std::uint32_t delay_s = 0) noexcept {
  ActionList l{};
  Action a{};
  a.entity = entity;
  a.attr = attr;
  a.value = v;
  a.delay_s = delay_s;
  l.add(a);
  return l;
}

inline void put_action(std::uint8_t* p, const Action& a) noexcept {
  detail::put_u16_le(p, a.entity);
  p[2] = a.attr;
  p[3] = static_cast<std::uint8_t>(a.value.type);
  p[4] = a.value.len;
  p[5] = a.value.raw[0];
  p[6] = a.value.raw[1];
  p[7] = a.value.raw[2];
  p[8] = a.value.raw[3];
  detail::put_u32_le(p + 9, a.delay_s);
}

// False when the bytes cannot be an action: an unknown value type, a length that
// does not match it, or a delay beyond the ceiling. A stored blob is checked
// before it is believed — half an action is worse than none.
inline bool get_action(const std::uint8_t* p, Action& out) noexcept {
  const auto t = static_cast<hubproto::ValueType>(p[3]);
  if (hubproto::value_size(t) == 0 || p[4] != hubproto::value_size(t)) return false;
  const std::uint32_t delay = detail::get_u32_le(p + 9);
  if (delay > kMaxActionDelayS) return false;
  out.entity = detail::get_u16_le(p);
  out.attr = p[2];
  out.value.type = t;
  out.value.len = p[4];
  out.value.raw[0] = p[5];
  out.value.raw[1] = p[6];
  out.value.raw[2] = p[7];
  out.value.raw[3] = p[8];
  out.delay_s = delay;
  return true;
}

// One count byte, then the actions themselves.
inline std::size_t action_list_wire_size(const ActionList& l) noexcept {
  return 1 + static_cast<std::size_t>(l.count) * kActionWireSize;
}

}  // namespace core
