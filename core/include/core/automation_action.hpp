// Can an automation's action be carried out right now?
//
// A schedule, a timer or a rule names an entity, an attribute and a value. Between the moment
// somebody wrote the automation and the moment it comes due, the device can be missing from the
// registry: a co-processor that starts a fresh declaration cycle drops its entities and declares
// them again a moment later (SPEC §4.4). That happens on an ordinary day — the Matter
// co-processor reboots into its commissioner image to add a device and back again, a Zigbee
// device joins or leaves and the coordinator says HELLO so the brain re-queries, an OTA image is
// swapped, a chip crashes and comes back.
//
// An action that lands in that gap cannot be sent at all: CommandDispatcher::send() refuses an
// entity the registry does not hold. And an automation that is consumed by an attempt which sent
// nothing is simply lost — ScheduleTable used to mark itself fired for the day and TimerTable used
// to delete itself before the action was even tried. Nothing in the hub ever retried it, and the
// history said it had fired.
//
// So the answer is asked for first, and the tables keep the automation until the action has
// actually gone out. This is the shared rule: the brain, the host tests and anything else that
// runs a stored action get the same one.
//
// Portable, allocation-free, radio-free.
#pragma once

#include <cstdint>

#include "hubproto/payload.hpp"

namespace core {

// A stored action's value may be "toggle": flip whatever the attribute is now. A Bool attribute
// can never hold U8 2, so that is what the tables store it as; it is resolved against the live
// state when the automation fires.
inline constexpr std::uint8_t kToggleRaw = 2;

inline bool is_toggle_value(const hubproto::Value& v) noexcept {
  return v.type == hubproto::ValueType::U8 && v.raw[0] == kToggleRaw;
}

inline hubproto::Value toggle_value() noexcept { return hubproto::Value::make_u8(kToggleRaw); }

enum class ActionReady : std::uint8_t {
  Ok = 0,        // the value is resolved and the registry will take the command
  NoEntity = 1,  // the entity or the attribute is not in the registry (a chip re-declaring, or gone for good)
  NoState = 2,   // "toggle", and nothing is known about the attribute's value yet
  BadType = 3,   // the stored value does not fit the attribute's type (a device that changed shape)
};

// Resolve a stored action against the registry. `out` receives the value to send (for a toggle,
// the opposite of the live one). Returns Ok only when CommandDispatcher::send() would accept it.
template <typename Registry>
ActionReady resolve_action(const Registry& reg, std::uint16_t entity, std::uint8_t attr,
                           const hubproto::Value& wanted, hubproto::Value& out) noexcept {
  hubproto::ValueType vt{};
  if (reg.find(entity) == nullptr || !reg.value_type_of(entity, attr, vt)) return ActionReady::NoEntity;
  if (is_toggle_value(wanted)) {
    hubproto::Value cur{};
    if (!reg.get_value(entity, attr, cur) || cur.type != hubproto::ValueType::Bool) {
      return ActionReady::NoState;
    }
    out = hubproto::Value::make_bool(!cur.as_bool());
    return vt == hubproto::ValueType::Bool ? ActionReady::Ok : ActionReady::BadType;
  }
  if (wanted.type != vt) return ActionReady::BadType;
  out = wanted;
  return ActionReady::Ok;
}

// Why the action could not go out, in words for a log line.
inline const char* action_ready_text(ActionReady r) noexcept {
  switch (r) {
    case ActionReady::Ok: return "ok";
    case ActionReady::NoEntity: return "the device is not in the registry right now";
    case ActionReady::NoState: return "nothing is known about its state yet, so there is nothing to flip";
    case ActionReady::BadType: return "the stored value no longer fits the attribute";
  }
  return "?";
}

}  // namespace core
