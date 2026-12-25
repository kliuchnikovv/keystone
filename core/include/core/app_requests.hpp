// Management operations of the app protocol (`req` / `res`, docs/app-protocol.md §5):
// names, rules, schedules and timers, plus the firmware update, the access card
// (token, certificate, relay) and the hub's own actions. Each operation parses its
// `args` JSON, checks it against the registry the same way the console does (and a
// little stricter: writable targets, value types and ranges), applies it to the
// container and reports an Outcome. Persisting to NVS and re-broadcasting stay with
// the caller, so this is portable and host-tested.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "core/app_protocol.hpp"
#include "core/button_map.hpp"
#include "core/civil_time.hpp"
#include "core/entity_registry.hpp"  // AttrState
#include "core/group_table.hpp"
#include "core/scene_table.hpp"

namespace core::app {

struct Outcome {
  bool ok = true;
  Err err = Err::Internal;
  char msg[40] = {};
  bool has_index = false;
  std::int64_t index = 0;
  bool has_counts = false;  // a scene was applied: sent / skipped
  std::int64_t sent = 0;
  std::int64_t skipped = 0;

  static Outcome fail(Err e, const char* m) {
    Outcome o;
    o.ok = false;
    o.err = e;
    std::strncpy(o.msg, m, sizeof(o.msg) - 1);
    return o;
  }
  static Outcome done() { return Outcome{}; }
  static Outcome counts(std::int64_t sent, std::int64_t skipped) {
    Outcome o;
    o.has_counts = true;
    o.sent = sent;
    o.skipped = skipped;
    return o;
  }
  static Outcome at(std::int64_t i) {
    Outcome o;
    o.has_index = true;
    o.index = i;
    return o;
  }
};

inline constexpr std::uint8_t kOnOffAttr = 0x01;
inline constexpr std::size_t kMaxNameChars = 23;  // EntityNames::MaxNameLen (24) minus the NUL
// A device name: 15 characters (a person can read it at a glance) and 30 bytes
// (the storage keeps 32, the NUL included).
inline constexpr std::size_t kMaxEntityNameChars = 15;
inline constexpr std::size_t kMaxEntityNameBytes = 30;

namespace detail {

template <typename Reader>
bool get_int(const Reader& r, int obj, const char* key, std::int64_t& out) {
  return r.get_i64(r.find(obj, key), out);
}

inline bool valid_entity_name(const char* s) {
  if (!s || s[0] == '\0') return false;
  // A name a person reads out loud: letters (any script), digits, spaces and a
  // little punctuation. At most 15 characters — a label, not a sentence — and at
  // most 30 bytes, so it still fits the 32-byte field it is stored in.
  std::size_t chars = 0;
  std::size_t bytes = 0;
  bool has_letter = false;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p != '\0'; ++p) {
    const unsigned char c = *p;
    if (++bytes > kMaxEntityNameBytes) return false;
    if ((c & 0xC0) == 0x80) continue;  // a continuation byte: part of the character above
    // A new character starts here.
    if (++chars > kMaxEntityNameChars) return false;
    if (c < 0x20 || c == 0x7F) return false;  // control characters
    if (c < 0x80) {
      const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
      if (letter) has_letter = true;
      const bool ok = letter || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_' ||
                       c == '.' || c == ',' || c == '&' || c == '\'' || c == '(' || c == ')';
      if (!ok) return false;
    } else {
      has_letter = true;  // any non-ASCII letter (Cyrillic, for one)
    }
  }
  if (!has_letter) return false;  // a name of digits would be read as an id
  // A name that reads as a number would be taken for an id at the console.
  char* end = nullptr;
  const unsigned long as_number = std::strtoul(s, &end, 0);
  (void)as_number;
  if (end != s && *end == '\0') return false;
  const std::size_t n = std::strlen(s);
  if (s[0] == ' ' || s[n - 1] == ' ') return false;  // no stray spaces at the edges
  return true;
}

// "HH:MM", exactly five characters.
inline bool parse_hhmm(const char* s, int& hour, int& minute) {
  if (std::strlen(s) != 5 || s[2] != ':') return false;
  for (int i : {0, 1, 3, 4}) if (s[i] < '0' || s[i] > '9') return false;
  hour = (s[0] - '0') * 10 + (s[1] - '0');
  minute = (s[3] - '0') * 10 + (s[4] - '0');
  return hour <= 23 && minute <= 59;
}

inline bool parse_cmp(const char* s, CmpOp& op) {
  if (!std::strcmp(s, "any")) op = CmpOp::Always;
  else if (!std::strcmp(s, "==")) op = CmpOp::Eq;
  else if (!std::strcmp(s, "!=")) op = CmpOp::Ne;
  else if (!std::strcmp(s, "<")) op = CmpOp::Lt;
  else if (!std::strcmp(s, "<=")) op = CmpOp::Le;
  else if (!std::strcmp(s, ">")) op = CmpOp::Gt;
  else if (!std::strcmp(s, ">=")) op = CmpOp::Ge;
  else return false;
  return true;
}

// "daily" | "weekdays" | "weekends" | ["mon", …]; a missing field means daily.
template <typename Reader>
bool parse_days(const Reader& r, int tok, std::uint8_t& mask) {
  if (tok < 0) {
    mask = kEveryDay;
    return true;
  }
  char s[12];
  if (r.is(tok, Reader::Type::String)) {
    if (!r.get_string(tok, s, sizeof(s))) return false;
    if (!std::strcmp(s, "daily")) mask = kEveryDay;
    else if (!std::strcmp(s, "weekdays")) mask = kWeekdays;
    else if (!std::strcmp(s, "weekends")) mask = kWeekend;
    else return false;
    return true;
  }
  if (!r.is(tok, Reader::Type::Array) || r.count(tok) == 0) return false;
  static const char* const kDay[7] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
  std::uint8_t m = 0;
  for (int i = 0; i < r.count(tok); ++i) {
    if (!r.get_string(r.at(tok, i), s, sizeof(s))) return false;
    int found = -1;
    for (int d = 0; d < 7; ++d) if (!std::strcmp(s, kDay[d])) found = d;
    if (found < 0) return false;
    m = static_cast<std::uint8_t>(m | (1u << found));
  }
  mask = m;
  return true;
}

// The on/off action of schedules and timers: on, off, or toggle (U8 2, as on the console).
template <typename Reader>
bool parse_action(const Reader& r, int obj, hubproto::Value& out) {
  char s[10];
  if (!r.get_string(r.find(obj, "action"), s, sizeof(s))) return false;
  if (!std::strcmp(s, "on")) out = hubproto::Value::make_bool(true);
  else if (!std::strcmp(s, "off")) out = hubproto::Value::make_bool(false);
  else if (!std::strcmp(s, "toggle")) out = hubproto::Value::make_u8(2);
  else return false;
  return true;
}

// "<where>: <detail>", truncated to fit. Spelled out rather than handed to snprintf
// because this is the deepest frame of the request path on the hub, and printf's own
// frame is what pushed the brain's main task over the end of its stack (a refused
// `automation.add` answered correctly and then jumped into .rodata).
inline void say(char* out, std::size_t cap, const char* where, const char* detail) noexcept {
  std::size_t n = 0;
  for (const char* p = where; *p != '\0' && n + 1 < cap; ++p) out[n++] = *p;
  if (n + 1 < cap) out[n++] = ':';
  if (n + 1 < cap) out[n++] = ' ';
  for (const char* p = detail; *p != '\0' && n + 1 < cap; ++p) out[n++] = *p;
  out[n] = '\0';
}

// "<prefix>[<i>]", for naming the item of a list that is wrong. Same reason as `say`.
inline void say_at(char* out, std::size_t cap, const char* prefix, unsigned i) noexcept {
  std::size_t n = 0;
  for (const char* p = prefix; *p != '\0' && n + 1 < cap; ++p) out[n++] = *p;
  if (n + 1 < cap) out[n++] = '[';
  char digits[12];
  std::size_t d = 0;
  do { digits[d++] = static_cast<char>('0' + i % 10); i /= 10; } while (i != 0 && d < sizeof(digits));
  while (d > 0 && n + 1 < cap) out[n++] = digits[--d];
  if (n + 1 < cap) out[n++] = ']';
  out[n] = '\0';
}

// Resolve {"entity": n, "attr": m} inside `obj` against the registry.
template <typename Reg, typename Reader>
bool lookup(const Reg& reg, const Reader& r, int obj, bool allow_chip, std::uint16_t& entity,
            std::uint8_t& attr, const AttrState*& state, Outcome& fail, const char* where) {
  char what[40];
  auto bad = [&](Err e, const char* detail) {
    say(what, sizeof(what), where, detail);
    fail = Outcome::fail(e, what);
    return false;
  };
  std::int64_t e = 0, a = 0;
  if (!get_int(r, obj, "entity", e) || e < 0 || e > 0xFFFF) return bad(Err::BadArgs, "entity");
  if (!get_int(r, obj, "attr", a) || a < 0 || a > 0xFF) return bad(Err::BadArgs, "attr");
  const auto* ent = reg.find(static_cast<std::uint16_t>(e));
  if (ent == nullptr || (!allow_chip && ent->device_type == hubproto::DeviceType::Chip)) {
    return bad(Err::NotFound, "no such entity");
  }
  state = nullptr;
  for (std::uint8_t i = 0; i < ent->attr_count; ++i) {
    if (ent->attrs[i].attr_id == a) state = &ent->attrs[i];
  }
  if (state == nullptr) return bad(Err::NotFound, "no such attribute");
  entity = static_cast<std::uint16_t>(e);
  attr = static_cast<std::uint8_t>(a);
  return true;
}

// The entity's on/off attribute, required to be a writable bool (schedules, timers).
template <typename Reg, typename Reader>
bool on_off_target(const Reg& reg, const Reader& r, int args, std::uint16_t& entity, Outcome& fail) {
  std::int64_t e = 0;
  if (!get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    fail = Outcome::fail(Err::BadArgs, "entity");
    return false;
  }
  const auto* ent = reg.find(static_cast<std::uint16_t>(e));
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    fail = Outcome::fail(Err::NotFound, "no such entity");
    return false;
  }
  for (std::uint8_t i = 0; i < ent->attr_count; ++i) {
    const AttrState& a = ent->attrs[i];
    if (a.attr_id == kOnOffAttr && a.value_type == hubproto::ValueType::Bool &&
        (a.flags & hubproto::kFlagWritable) != 0) {
      entity = static_cast<std::uint16_t>(e);
      return true;
    }
  }
  fail = Outcome::fail(Err::BadArgs, "entity has no on/off switch");
  return false;
}

// A `group` field: the id of a group that exists. Keys and requests name a group by id, never
// by name, because an invisible group (one that belongs to a key) has no name.
template <typename Groups, typename Reader>
bool group_ref(const Groups& groups, const Reader& r, int args, std::uint8_t& id, Outcome& fail) {
  std::int64_t g = 0;
  if (!get_int(r, args, "group", g) || g < 1 || g > 0xFF) {
    fail = Outcome::fail(Err::BadArgs, "group: an id");
    return false;
  }
  if (groups.find_by_id(static_cast<std::uint8_t>(g)) == nullptr) {
    fail = Outcome::fail(Err::NotFound, "no such group");
    return false;
  }
  id = static_cast<std::uint8_t>(g);
  return true;
}

// Is this a device the hub can switch? A group holds only things with a writable on/off, which
// is what makes "turn the group off" mean the same for every member.
template <typename Reg>
bool switchable(const Reg& reg, std::uint16_t id) {
  const auto* ent = reg.find(id);
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) return false;
  for (std::uint8_t i = 0; i < ent->attr_count; ++i) {
    const AttrState& a = ent->attrs[i];
    if (a.attr_id == kOnOffAttr && a.value_type == hubproto::ValueType::Bool &&
        (a.flags & hubproto::kFlagWritable) != 0) {
      return true;
    }
  }
  return false;
}

// What a schedule or timer does: either {entity, action} (on/off/toggle of a switch) or {scene: "name"}
// (apply that scene). A scene is stored as the reserved target (kSceneTarget, attr = scene id).
template <typename Reg, typename Scenes, typename Reader>
bool action_target(const Reg& reg, const Scenes& scenes, const Reader& r, int args, std::uint16_t& entity,
                   std::uint8_t& attr, hubproto::Value& value, Outcome& fail) {
  const int sc = r.find(args, "scene");
  if (sc < 0) {
    if (!parse_action(r, args, value)) {
      fail = Outcome::fail(Err::BadArgs, "action: on, off or toggle (or scene)");
      return false;
    }
    attr = kOnOffAttr;
    return on_off_target(reg, r, args, entity, fail);
  }
  if (r.find(args, "entity") >= 0 || r.find(args, "action") >= 0) {
    fail = Outcome::fail(Err::BadArgs, "scene excludes entity/action");
    return false;
  }
  char name[kMaxNameChars + 2];
  if (!r.get_string(sc, name, sizeof(name)) || !core::valid_scene_name(name)) {
    fail = Outcome::fail(Err::BadArgs, "scene: a scene name");
    return false;
  }
  const auto* found = scenes.find(name);
  if (found == nullptr) {
    fail = Outcome::fail(Err::NotFound, "no such scene");
    return false;
  }
  entity = core::kSceneTarget;
  attr = found->id;
  value = hubproto::Value::make_bool(true);
  return true;
}

// The remote a button request is about: an entity that exists and is a button. A button is
// not a device you switch, so the usual "not a chip" check is not enough here — pointing a
// gesture at a plug would store a row nothing ever reads.
template <typename Reg, typename Reader>
bool button_entity(const Reg& reg, const Reader& r, int args, std::uint16_t& entity, Outcome& fail) {
  std::int64_t e = 0;
  if (!get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    fail = Outcome::fail(Err::BadArgs, "entity");
    return false;
  }
  const auto* ent = reg.find(static_cast<std::uint16_t>(e));
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    fail = Outcome::fail(Err::NotFound, "no such entity");
    return false;
  }
  if (ent->device_type != hubproto::DeviceType::Button) {
    fail = Outcome::fail(Err::BadArgs, "that device is not a button");
    return false;
  }
  entity = static_cast<std::uint16_t>(e);
  return true;
}

// Which key, or which way of pressing it. Release is deliberately not assignable: it ends a
// hold rather than being a thing a person chooses.
template <typename Reader>
bool button_gesture(const Reader& r, int args, Gesture& out, Outcome& fail) {
  char name[12];
  if (!r.get_string(r.find(args, "gesture"), name, sizeof(name)) ||
      !core::gesture_from_name(name, out)) {
    fail = Outcome::fail(Err::BadArgs, "gesture: on, off, press, up, …");
    return false;
  }
  return true;
}

// A device this remote may be pointed at for a given op.
//
// `named` says whether the person chose the attribute (`set {attr: n}`) or the op implied it
// (toggle means on/off, dim means brightness). That decides what a miss means: an attribute
// they named and the device does not have is NotFound, while an op the device cannot do at all
// is a fact about the device — BadArgs with `lacks`, which the app shows as it stands.
template <typename Reg, typename Reader>
bool button_target(const Reg& reg, const Reader& r, int args, std::uint8_t want_attr,
                   const char* lacks, std::uint16_t& entity, const AttrState*& state,
                   Outcome& fail, bool named = false) {
  std::int64_t t = 0;
  if (!get_int(r, args, "target", t) || t < 0 || t > 0xFFFF) {
    fail = Outcome::fail(Err::BadArgs, "target");
    return false;
  }
  const auto* ent = reg.find(static_cast<std::uint16_t>(t));
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    fail = Outcome::fail(Err::NotFound, "no such target");
    return false;
  }
  for (std::uint8_t i = 0; i < ent->attr_count; ++i) {
    const AttrState& a = ent->attrs[i];
    if (a.attr_id != want_attr) continue;
    if ((a.flags & hubproto::kFlagWritable) == 0) {
      fail = named ? Outcome::fail(Err::ReadOnly, "that attribute is read-only")
                   : Outcome::fail(Err::BadArgs, lacks);
      return false;
    }
    entity = static_cast<std::uint16_t>(t);
    state = &a;
    return true;
  }
  fail = named ? Outcome::fail(Err::NotFound, "no such attribute")
               : Outcome::fail(Err::BadArgs, lacks);
  return false;
}

// What a ButtonMap refusal means to the person holding the remote. Zigbee binds a whole
// (endpoint, cluster), so a bound remote acts on its own: the hub neither counts its presses
// nor runs anything for it, and the two ways of using a remote exclude each other.
template <typename Map>
Outcome button_err(typename Map::Err e) {
  switch (e) {
    case Map::Err::Ok: return Outcome::done();
    case Map::Err::Full: return Outcome::fail(Err::TableFull, "no room for more buttons");
    case Map::Err::NoButton: return Outcome::fail(Err::NotFound, "nothing set for that button");
    case Map::Err::BoundExcludesSynth:
      return Outcome::fail(Err::BadArgs, "it is bound: no double press");
    case Map::Err::BoundExcludesActions:
      return Outcome::fail(Err::BadArgs, "it is bound; unbind it first");
    case Map::Err::ActionsExcludeBound:
      return Outcome::fail(Err::BadArgs, "its keys do something; clear them");
  }
  return Outcome::fail(Err::Internal, "button");
}

}  // namespace detail

// ---- buttons -------------------------------------------------------------------------
//
// What each press of a remote does (SPEC §6.1). `button.set` writes one gesture,
// `button.clear` removes it, and `button.bind` / `button.unbind` hand the remote to the
// device itself so its keys keep working while the hub is down.

/** `button.set {entity, gesture, op, …}`. `op` is none | set | toggle | dim_up | dim_down |
 *  scene; `set` and the dim ops take a `target`, `set` also a `value` (and optionally an
 *  `attr`, defaulting to the on/off switch), and `scene` takes a scene name. `toggle` and `set`
 *  take `group` instead of `target` to switch a whole group. */
template <typename Reg, typename Map, typename Scenes, typename Groups, typename Reader>
Outcome button_set(const Reg& reg, Map& map, const Scenes& scenes, const Groups& groups,
                   const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  Outcome fail;
  std::uint16_t button = 0;
  if (!detail::button_entity(reg, r, args, button, fail)) return fail;
  Gesture g{};
  if (!detail::button_gesture(r, args, g, fail)) return fail;

  // A native gesture this remote has never sent is almost certainly the app guessing: the wire
  // says only that the device has an `event` attribute, never which codes it uses, so the hub
  // learns them from real presses. Double and Triple are counted by the hub, so they need no
  // sighting.
  if (is_native_gesture(g)) {
    const auto* known = map.find(button);
    if (known == nullptr || (known->seen & seen_bit(event_of(g))) == 0) {
      return Outcome::fail(Err::BadArgs, "that key has not been pressed yet");
    }
  }

  char op[10];
  if (!r.get_string(r.find(args, "op"), op, sizeof(op))) {
    return Outcome::fail(Err::BadArgs, "op: none, set, toggle, dim_up, …");
  }

  typename Map::Binding b;
  if (!std::strcmp(op, "none")) {
    b = typename Map::Binding{};
  } else if (!std::strcmp(op, "toggle")) {
    if (r.find(args, "group") >= 0) {
      std::uint8_t gid = 0;
      if (!detail::group_ref(groups, r, args, gid, fail)) return fail;
      b.op = Op::Toggle;
      b.entity = core::kGroupTarget;
      b.attr = gid;
      return detail::button_err<Map>(map.set(button, g, b));
    }
    const AttrState* st = nullptr;
    if (!detail::button_target(reg, r, args, kOnOffAttr, "target has no on/off switch", b.entity,
                               st, fail)) {
      return fail;
    }
    if (st->value_type != hubproto::ValueType::Bool) {
      return Outcome::fail(Err::BadArgs, "target has no on/off switch");
    }
    b.op = Op::Toggle;
    b.attr = kOnOffAttr;
  } else if (!std::strcmp(op, "dim_up") || !std::strcmp(op, "dim_down")) {
    const AttrState* st = nullptr;
    if (!detail::button_target(reg, r, args, hubproto::attr::kBrightness,
                               "target has no brightness", b.entity, st, fail)) {
      return fail;
    }
    b.op = op[4] == 'u' ? Op::DimUp : Op::DimDown;
    b.attr = hubproto::attr::kBrightness;
  } else if (!std::strcmp(op, "set")) {
    if (r.find(args, "group") >= 0) {
      std::uint8_t gid = 0;
      if (!detail::group_ref(groups, r, args, gid, fail)) return fail;
      bool on = false;
      if (!r.get_bool(r.find(args, "value"), on)) {
        return Outcome::fail(Err::BadArgs, "value: true or false");
      }
      b.op = Op::Set;
      b.entity = core::kGroupTarget;
      b.attr = gid;
      b.value = hubproto::Value::make_bool(on);
      return detail::button_err<Map>(map.set(button, g, b));
    }
    std::int64_t a = kOnOffAttr;
    const bool named = r.find(args, "attr") >= 0;
    if (named && (!detail::get_int(r, args, "attr", a) || a < 0 || a > 0xFF)) {
      return Outcome::fail(Err::BadArgs, "attr");
    }
    const AttrState* st = nullptr;
    if (!detail::button_target(reg, r, args, static_cast<std::uint8_t>(a),
                               "target has no on/off switch", b.entity, st, fail, named)) {
      return fail;
    }
    if (!to_value(read_scalar(r, r.find(args, "value")), st->value_type, b.value)) {
      return Outcome::fail(Err::BadArgs, "value does not fit the attribute");
    }
    b.op = Op::Set;
    b.attr = static_cast<std::uint8_t>(a);
  } else if (!std::strcmp(op, "scene")) {
    char name[kMaxNameChars + 2];
    if (!r.get_string(r.find(args, "scene"), name, sizeof(name)) || !core::valid_scene_name(name)) {
      return Outcome::fail(Err::BadArgs, "scene: a scene name");
    }
    const auto* found = scenes.find(name);
    if (found == nullptr) return Outcome::fail(Err::NotFound, "no such scene");
    b.op = Op::Scene;
    b.entity = core::kSceneTarget;
    b.attr = found->id;
  } else {
    return Outcome::fail(Err::BadArgs, "op: none, set, toggle, dim_up, …");
  }

  return detail::button_err<Map>(map.set(button, g, b));
}

/** `button.clear {entity, gesture}` — that key stops doing anything. */
template <typename Reg, typename Map, typename Reader>
Outcome button_clear(const Reg& reg, Map& map, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  Outcome fail;
  std::uint16_t button = 0;
  if (!detail::button_entity(reg, r, args, button, fail)) return fail;
  Gesture g{};
  if (!detail::button_gesture(r, args, g, fail)) return fail;
  if (!map.clear(button, g)) return Outcome::fail(Err::NotFound, "that key does nothing already");
  return Outcome::done();
}

/** `button.bind {entity, group}` — hand the remote to a whole group, so one key switches every
 *  member with no hub in the path. Every member must sit on the same radio as the remote (that
 *  radio is what carries the binding), and the group must have at least one member.
 *
 *  The caller sends the BIND message to the coordinator; this only records the intent. */
template <typename Reg, typename Map, typename Groups, typename Reader>
Outcome button_bind_group(const Reg& reg, Map& map, const Groups& groups, const Reader& r,
                          int args, std::uint8_t& gid_out) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  Outcome fail;
  std::uint16_t button = 0;
  if (!detail::button_entity(reg, r, args, button, fail)) return fail;
  std::int64_t gid = 0;
  if (!detail::get_int(r, args, "group", gid) || gid < 1 || gid > 255) {
    return Outcome::fail(Err::BadArgs, "group");
  }
  const auto* g = groups.find_by_id(static_cast<std::uint8_t>(gid));
  if (g == nullptr) return Outcome::fail(Err::NotFound, "no such group");
  if (g->count == 0) return Outcome::fail(Err::BadArgs, "that group has nobody in it");
  for (std::uint8_t i = 0; i < g->count; ++i) {
    const auto* ent = reg.find(g->members[i]);
    const AttrState* st = nullptr;
    if (ent != nullptr) {
      for (std::uint8_t k = 0; k < ent->attr_count; ++k) {
        if (ent->attrs[k].attr_id == kOnOffAttr) { st = &ent->attrs[k]; break; }
      }
    }
    if (st == nullptr || st->value_type != hubproto::ValueType::Bool ||
        (st->flags & hubproto::kFlagWritable) == 0) {
      return Outcome::fail(Err::NotFound, "a member of that group is gone");
    }
    // A radio binding reaches only what that radio owns, exactly as for a single device: the
    // Zigbee coordinator cannot bind a remote to a Matter lamp. Refusing here keeps the
    // remote alive — a binding the radio cannot make would leave it doing nothing at all.
    if ((g->members[i] >> 8) != (button >> 8)) {
      return Outcome::fail(Err::BadArgs, "that group is not all on this radio");
    }
  }
  const auto err = map.bind_group(button, static_cast<std::uint8_t>(gid));
  if (err != Map::Err::Ok) return detail::button_err<Map>(err);
  gid_out = static_cast<std::uint8_t>(gid);
  return Outcome::done();
}

/** `button.bind {entity, target}` — hand the remote to the device, so it keeps working with no
 *  hub. The caller sends the BIND message to the coordinator; this only records the intent. */
template <typename Reg, typename Map, typename Reader>
Outcome button_bind(const Reg& reg, Map& map, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  Outcome fail;
  std::uint16_t button = 0;
  if (!detail::button_entity(reg, r, args, button, fail)) return fail;
  std::uint16_t target = 0;
  const AttrState* st = nullptr;
  if (!detail::button_target(reg, r, args, kOnOffAttr, "target has no on/off switch", target, st,
                             fail)) {
    return fail;
  }
  if (st->value_type != hubproto::ValueType::Bool) {
    return Outcome::fail(Err::BadArgs, "target has no on/off switch");
  }
  // A radio binding reaches only what that radio owns: the Zigbee coordinator cannot bind a
  // remote to a Matter device. Without this the hub would record a binding the radio can
  // never make, and the remote would be dead in every direction at once — the chip refuses
  // it, the hub's own functions are refused too (a bound remote has none), and its tile
  // leaves the room. The owning chip is the entity id's high byte.
  if ((target >> 8) != (button >> 8)) {
    return Outcome::fail(Err::BadArgs, "it is on another chip");
  }
  return detail::button_err<Map>(map.bind(button, target));
}

/** `button.unbind {entity}` — the hub takes the remote back. Unbinding one that is not bound is
 *  not an error: the app asks for a state, not for a transition. */
template <typename Reg, typename Map, typename Reader>
Outcome button_unbind(const Reg& reg, Map& map, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  Outcome fail;
  std::uint16_t button = 0;
  if (!detail::button_entity(reg, r, args, button, fail)) return fail;
  map.unbind(button);
  return Outcome::done();
}

/** `button.learn {entity}` — the app's setup screen is open on this remote, so count its
 *  presses even though nothing on it needs counting yet.
 *
 *  Counting is normally off until a key has a double or a triple on it, because waiting out
 *  the window to learn a press was single is felt in the hand. That rule left the person with
 *  no way in: the screen asks them to press a key twice to see which row it is, and a press
 *  nobody counts can never read as two. While the screen is open the latency costs nothing —
 *  they are setting the remote up, not using it — so the screen says it is watching, and the
 *  caller keeps that window open for as long as it lasts. This only names the remote; how long
 *  the window runs is the caller's to decide. */
template <typename Reg, typename Reader>
Outcome button_learn(const Reg& reg, const Reader& r, int args, std::uint16_t& entity) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  Outcome fail;
  if (!detail::button_entity(reg, r, args, entity, fail)) return fail;
  return Outcome::done();
}

// ---- names ---------------------------------------------------------------------------

template <typename Reg, typename Reader>
Outcome name_set(Reg& reg, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t e = 0;
  if (!detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) return Outcome::fail(Err::BadArgs, "entity");
  const auto id = static_cast<std::uint16_t>(e);
  const auto* ent = reg.find(id);
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) return Outcome::fail(Err::NotFound, "no such entity");
  char name[kMaxEntityNameBytes + 2];
  if (!r.get_string(r.find(args, "name"), name, sizeof(name))) return Outcome::fail(Err::BadArgs, "name");
  if (!detail::valid_entity_name(name)) {
    return Outcome::fail(Err::BadArgs, "name: up to 15 characters, letters and spaces");
  }
  const auto* other = reg.find_by_name(name);
  if (other != nullptr && other->entity_id != id) return Outcome::fail(Err::BadArgs, "name in use");
  if (!reg.set_name(id, name)) return Outcome::fail(Err::TableFull, "no room for more names");
  return Outcome::done();
}

template <typename Reg, typename Reader>
Outcome name_clear(Reg& reg, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t e = 0;
  if (!detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) return Outcome::fail(Err::BadArgs, "entity");
  const auto id = static_cast<std::uint16_t>(e);
  if (reg.find(id) == nullptr) return Outcome::fail(Err::NotFound, "no such entity");
  reg.clear_name(id);
  return Outcome::done();
}

// ---- rooms -------------------------------------------------------------------------------
//
// A room is where a device lives ("Kitchen"). Unlike a name, it is shared by as many
// devices as the person likes, and it is free text: the app offers the rooms that
// already exist and lets a new one be typed.

/** How long a room name may be, in bytes (without the terminator). */
inline constexpr std::size_t kMaxRoomNameBytes = 32;

template <typename Reg, typename Reader>
Outcome room_set(Reg& reg, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t e = 0;
  if (!detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    return Outcome::fail(Err::BadArgs, "entity");
  }
  const auto id = static_cast<std::uint16_t>(e);
  // A chip is a radio, not a device: it has no room. Everything else that the
  // registry knows (including a Matter device on the pseudo-chip) does.
  const auto* ent = reg.find(id);
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    return Outcome::fail(Err::NotFound, "no such entity");
  }
  char room[kMaxRoomNameBytes + 2];
  if (!r.get_string(r.find(args, "room"), room, sizeof(room))) {
    return Outcome::fail(Err::BadArgs, "room");
  }
  // The same rules as a name: a person writes it, so letters, digits, spaces and
  // a few marks — and it must not be empty.
  if (!detail::valid_entity_name(room)) {
    return Outcome::fail(Err::BadArgs, "room: up to 15 characters, letters and spaces");
  }
  if (!reg.set_room(id, room)) return Outcome::fail(Err::TableFull, "no room for more devices");
  return Outcome::done();
}

template <typename Reg, typename Reader>
Outcome room_clear(Reg& reg, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t e = 0;
  if (!detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    return Outcome::fail(Err::BadArgs, "entity");
  }
  const auto id = static_cast<std::uint16_t>(e);
  const auto* ent = reg.find(id);
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    return Outcome::fail(Err::NotFound, "no such entity");
  }
  reg.clear_room(id);
  return Outcome::done();
}

// ---- icons -------------------------------------------------------------------------------
//
// An icon says what a device is *for* ("kettle", "garland"). A smart socket is a socket
// to the radio; to the person it is the kettle. It is not free text but a slug the app
// picked from its own set, so a hub that has never heard of a slug keeps it unchanged
// and an older app that does not know it falls back to the icon of the device type.

template <typename Reg, typename Reader>
Outcome icon_set(Reg& reg, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t e = 0;
  if (!detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    return Outcome::fail(Err::BadArgs, "entity");
  }
  const auto id = static_cast<std::uint16_t>(e);
  // A chip is a radio, not a device: it is not for anything. Everything else the
  // registry knows (a Matter device on the pseudo-chip included) is.
  const auto* ent = reg.find(id);
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    return Outcome::fail(Err::NotFound, "no such entity");
  }
  char icon[core::kMaxIconSlugBytes + 2];
  if (!r.get_string(r.find(args, "icon"), icon, sizeof(icon))) {
    return Outcome::fail(Err::BadArgs, "icon");
  }
  if (!core::valid_icon_slug(icon)) {
    return Outcome::fail(Err::BadArgs, "icon: up to 15 characters, a-z 0-9 and -");
  }
  if (!reg.set_icon(id, icon)) return Outcome::fail(Err::TableFull, "no room for more icons");
  return Outcome::done();
}

template <typename Reg, typename Reader>
Outcome icon_clear(Reg& reg, const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t e = 0;
  if (!detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    return Outcome::fail(Err::BadArgs, "entity");
  }
  const auto id = static_cast<std::uint16_t>(e);
  const auto* ent = reg.find(id);
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    return Outcome::fail(Err::NotFound, "no such entity");
  }
  reg.clear_icon(id);
  return Outcome::done();
}

// ---- history -------------------------------------------------------------------------

// `history`: {"before": seq, "limit": n, "entity": id}, every member optional. `before` pages back
// (events strictly older than it; 0 or absent = from the newest), `limit` is 1..kHistoryPage, `entity`
// keeps only events about that entity (also one that has since been removed: its history stays).
struct HistoryQuery {
  std::uint32_t before = 0;
  std::size_t limit = kHistoryPage;
  bool entity_only = false;
  std::uint16_t entity = 0;
};

template <typename Reader>
Outcome history_parse(const Reader& r, int args, HistoryQuery& q) {
  q = HistoryQuery{};
  if (args < 0) return Outcome::done();
  std::int64_t v = 0;
  if (r.find(args, "before") >= 0) {
    if (!detail::get_int(r, args, "before", v) || v < 0 || v > 0xFFFFFFFFll) return Outcome::fail(Err::BadArgs, "before");
    q.before = static_cast<std::uint32_t>(v);
  }
  if (r.find(args, "limit") >= 0) {
    if (!detail::get_int(r, args, "limit", v) || v < 1 || v > static_cast<std::int64_t>(kHistoryPage)) {
      return Outcome::fail(Err::BadArgs, "limit: 1..24");
    }
    q.limit = static_cast<std::size_t>(v);
  }
  if (r.find(args, "entity") >= 0) {
    if (!detail::get_int(r, args, "entity", v) || v < 0 || v > 0xFFFF) return Outcome::fail(Err::BadArgs, "entity");
    q.entity_only = true;
    q.entity = static_cast<std::uint16_t>(v);
  }
  return Outcome::done();
}

// ---- automations: rules, schedules and timers, one family ----------------------------
//
// Outside the hub there is one kind of thing — an automation — addressed by an
// id from one space, carrying a name, a switch and a LIST of steps. Which table
// holds it follows from what starts it: a `when` makes it a rule, a `time` makes
// it a schedule, and neither makes it a timer. The person never picks a table,
// and two automations never share a number.

enum class AutoKind : std::uint8_t { Rule, Schedule, Timer };

namespace detail {

// One step: a device attribute, a scene, or a group. `after` is its own delay in
// seconds; 0 means "at once".
template <typename Reg, typename Scenes, typename Groups, typename Reader>
bool parse_step(const Reg& reg, const Scenes& scenes, const Groups& groups, const Reader& r,
                int obj, Action& out, Outcome& fail) {
  out = Action{};
  if (obj < 0 || !r.is(obj, Reader::Type::Object)) {
    fail = Outcome::fail(Err::BadArgs, "then: a step is an object");
    return false;
  }
  const int at = r.find(obj, "after");
  if (at >= 0) {
    std::int64_t after = 0;
    if (!r.get_i64(at, after) || after < 0 || after > static_cast<std::int64_t>(kMaxActionDelayS)) {
      fail = Outcome::fail(Err::BadArgs, "after: 0..604800");
      return false;
    }
    out.delay_s = static_cast<std::uint32_t>(after);
  }

  const int kinds = (r.find(obj, "scene") >= 0 ? 1 : 0) + (r.find(obj, "group") >= 0 ? 1 : 0) +
                    (r.find(obj, "entity") >= 0 ? 1 : 0);
  if (kinds != 1) {
    fail = Outcome::fail(Err::BadArgs, "then: a device, a scene or a group");
    return false;
  }

  if (r.find(obj, "scene") >= 0) {
    if (r.find(obj, "attr") >= 0 || r.find(obj, "value") >= 0 || r.find(obj, "action") >= 0) {
      fail = Outcome::fail(Err::BadArgs, "then: a scene is the whole step");
      return false;
    }
    char name[kMaxNameChars + 2];
    if (!r.get_string(r.find(obj, "scene"), name, sizeof(name)) || !core::valid_scene_name(name)) {
      fail = Outcome::fail(Err::BadArgs, "scene: a scene name");
      return false;
    }
    const auto* found = scenes.find(name);
    if (found == nullptr) {
      fail = Outcome::fail(Err::NotFound, "no such scene");
      return false;
    }
    out.entity = core::kSceneTarget;
    out.attr = found->id;
    out.value = hubproto::Value::make_bool(true);
    return true;
  }

  if (r.find(obj, "group") >= 0) {
    if (r.find(obj, "attr") >= 0 || r.find(obj, "value") >= 0) {
      fail = Outcome::fail(Err::BadArgs, "then: a group takes an action, not an attribute");
      return false;
    }
    std::uint8_t gid = 0;
    if (!group_ref(groups, r, obj, gid, fail)) return false;
    if (!parse_action(r, obj, out.value)) {
      fail = Outcome::fail(Err::BadArgs, "action: on, off or toggle");
      return false;
    }
    out.entity = core::kGroupTarget;
    out.attr = gid;
    return true;
  }

  // A device: the on/off word, or an attribute with a value.
  if (r.find(obj, "action") >= 0) {
    if (!parse_action(r, obj, out.value)) {
      fail = Outcome::fail(Err::BadArgs, "action: on, off or toggle");
      return false;
    }
    out.attr = kOnOffAttr;
    return on_off_target(reg, r, obj, out.entity, fail);
  }
  const AttrState* ts = nullptr;
  if (!lookup(reg, r, obj, false, out.entity, out.attr, ts, fail, "then")) return false;
  if ((ts->flags & hubproto::kFlagWritable) == 0) {
    fail = Outcome::fail(Err::ReadOnly, "then: attribute is read-only");
    return false;
  }
  if (!to_value(read_scalar(r, r.find(obj, "value")), ts->value_type, out.value)) {
    fail = Outcome::fail(Err::BadArgs, "then.value does not fit the attribute");
    return false;
  }
  return true;
}

template <typename Reg, typename Scenes, typename Groups, typename Reader>
bool parse_action_list(const Reg& reg, const Scenes& scenes, const Groups& groups, const Reader& r,
                       int then, ActionList& out, Outcome& fail) {
  out = ActionList{};
  if (then < 0 || !r.is(then, Reader::Type::Array) || r.count(then) == 0) {
    fail = Outcome::fail(Err::BadArgs, "then: a list of steps");
    return false;
  }
  if (r.count(then) > static_cast<int>(kMaxActions)) {
    fail = Outcome::fail(Err::TableFull, "then: at most 8 steps");
    return false;
  }
  for (int i = 0; i < r.count(then); ++i) {
    Action a{};
    if (!parse_step(reg, scenes, groups, r, r.at(then, i), a, fail)) return false;
    out.add(a);
  }
  return true;
}

// Everything one request says about an automation, before any table is touched:
// nothing is half-applied when the last field turns out to be wrong.
struct AutomationDraft {
  AutoKind      kind = AutoKind::Timer;
  char          name[kAutomationNameCap] = {};
  bool          enabled = true;
  ActionList    actions{};
  Rule          rule{};                 // kind == Rule
  std::uint16_t point = 0;              // kind == Schedule
  std::uint8_t  days = kEveryDay;
  std::int32_t  once = 0;
};

template <typename Reg, typename Scenes, typename Groups, typename Reader>
bool parse_automation(Reg& reg, const Scenes& scenes, const Groups& groups, const Reader& r,
                      int args, std::int32_t today, AutomationDraft& d, Outcome& fail) {
  if (args < 0) {
    fail = Outcome::fail(Err::BadArgs, "args");
    return false;
  }
  const int name_tok = r.find(args, "name");
  if (name_tok >= 0) {
    char n[kMaxEntityNameBytes + 2];
    if (!r.get_string(name_tok, n, sizeof(n)) || !valid_entity_name(n)) {
      fail = Outcome::fail(Err::BadArgs, "name: up to 15 characters");
      return false;
    }
    std::strncpy(d.name, n, kAutomationNameCap - 1);
  }
  const int en = r.find(args, "enabled");
  if (en >= 0 && !r.get_bool(en, d.enabled)) {
    fail = Outcome::fail(Err::BadArgs, "enabled: true or false");
    return false;
  }

  if (!parse_action_list(reg, scenes, groups, r, r.find(args, "then"), d.actions, fail)) return false;

  const int when = r.find(args, "when");
  const int time = r.find(args, "time");
  if (when >= 0 && time >= 0) {
    fail = Outcome::fail(Err::BadArgs, "when and time exclude each other");
    return false;
  }

  if (when >= 0) {
    d.kind = AutoKind::Rule;
    Rule& ru = d.rule;
    ru.match = nullptr;
    const AttrState* ws = nullptr;
    if (!lookup(reg, r, when, true, ru.trigger_entity, ru.trigger_attr, ws, fail, "when")) return false;
    char opname[6];
    if (!r.get_string(r.find(when, "op"), opname, sizeof(opname)) || !parse_cmp(opname, ru.op)) {
      fail = Outcome::fail(Err::BadArgs, "when.op");
      return false;
    }
    if (ru.op == CmpOp::Always) {
      ru.operand.type = ws->value_type;
      ru.operand.len = static_cast<std::uint8_t>(hubproto::value_size(ws->value_type));
    } else if (!to_value(read_scalar(r, r.find(when, "value")), ws->value_type, ru.operand)) {
      fail = Outcome::fail(Err::BadArgs, "when.value does not fit the attribute");
      return false;
    }

    const int between = r.find(args, "between");
    if (between >= 0) {
      char from[16], to[16];
      std::uint16_t p1 = 0, p2 = 0;
      if (!r.get_string(r.find(between, "from"), from, sizeof(from)) || !parse_time_point(from, p1) ||
          !r.get_string(r.find(between, "to"), to, sizeof(to)) || !parse_time_point(to, p2) || p1 == p2) {
        fail = Outcome::fail(Err::BadArgs, "between: HH:MM or sunrise/sunset[+-min], two different times");
        return false;
      }
      ru.window_start = p1;
      ru.window_end = p2;
    }

    const int cond = r.find(args, "and");
    if (cond >= 0) {
      const AttrState* cs = nullptr;
      if (!lookup(reg, r, cond, true, ru.cond_entity, ru.cond_attr, cs, fail, "and")) return false;
      char cop[6];
      if (!r.get_string(r.find(cond, "op"), cop, sizeof(cop)) || !parse_cmp(cop, ru.cond_op) ||
          ru.cond_op == CmpOp::Always) {
        fail = Outcome::fail(Err::BadArgs, "and.op");
        return false;
      }
      if (!to_value(read_scalar(r, r.find(cond, "value")), cs->value_type, ru.cond_operand)) {
        fail = Outcome::fail(Err::BadArgs, "and.value does not fit the attribute");
        return false;
      }
      ru.has_cond = true;
    }

    const int cd = r.find(args, "cooldown_s");
    if (cd >= 0) {
      std::int64_t s = 0;
      if (!r.get_i64(cd, s) || s < 1 || s > 65535) {
        fail = Outcome::fail(Err::BadArgs, "cooldown_s: 1..65535");
        return false;
      }
      ru.cooldown_s = static_cast<std::uint16_t>(s);
    }
    return true;
  }

  if (time >= 0) {
    d.kind = AutoKind::Schedule;
    char t[16];
    if (!r.get_string(time, t, sizeof(t)) || !parse_time_point(t, d.point)) {
      fail = Outcome::fail(Err::BadArgs, "time: HH:MM or sunrise/sunset[+-min]");
      return false;
    }
    if (!parse_days(r, r.find(args, "days"), d.days)) {
      fail = Outcome::fail(Err::BadArgs, "days");
      return false;
    }
    const int date_tok = r.find(args, "date");
    if (date_tok >= 0) {
      char dt[16];
      if (r.find(args, "days") >= 0) {
        fail = Outcome::fail(Err::BadArgs, "date and days exclude each other");
        return false;
      }
      if (!r.get_string(date_tok, dt, sizeof(dt)) || !parse_date(dt, d.once)) {
        fail = Outcome::fail(Err::BadArgs, "date: YYYY-MM-DD");
        return false;
      }
      if (today != 0 && d.once < today) {
        fail = Outcome::fail(Err::BadArgs, "date is in the past");
        return false;
      }
    }
    return true;
  }

  // Nothing starts it but the clock running down: a timer. Every step needs a
  // delay, because a timer with nothing to wait for is a scene with no name.
  d.kind = AutoKind::Timer;
  for (std::uint8_t i = 0; i < d.actions.count; ++i) {
    if (d.actions.items[i].delay_s == 0) {
      fail = Outcome::fail(Err::BadArgs, "a timer needs after on every step");
      return false;
    }
  }
  return true;
}

template <typename Engine, typename Sched, typename Timers>
struct IdProbe {
  const Engine* rules;
  const Sched* sched;
  const Timers* timers;
};

template <typename Engine, typename Sched, typename Timers>
bool id_taken(void* ctx, std::uint8_t id) {
  const auto* p = static_cast<IdProbe<Engine, Sched, Timers>*>(ctx);
  return p->rules->find_by_id(id) != nullptr || p->sched->find_by_id(id) != nullptr ||
         p->timers->has_owner(id);
}

// Where does this id live now?
template <typename Engine, typename Sched, typename Timers>
bool find_kind(const Engine& rules, const Sched& sched, const Timers& timers, std::uint8_t id,
               AutoKind& out) {
  if (rules.find_by_id(id) != nullptr) { out = AutoKind::Rule; return true; }
  if (sched.find_by_id(id) != nullptr) { out = AutoKind::Schedule; return true; }
  if (timers.has_owner(id)) { out = AutoKind::Timer; return true; }
  return false;
}

// Put a parsed draft into its table under `id`. Nothing is left half-written: a
// timer that runs out of room takes back the steps it had already armed.
template <typename Engine, typename Sched, typename Timers>
Outcome place(Engine& rules, Sched& sched, Timers& timers, const AutomationDraft& d,
              std::uint8_t id, std::uint32_t now_ms, std::uint64_t now_epoch_s) {
  if (d.kind == AutoKind::Rule) {
    Rule ru = d.rule;
    ru.id = id;
    ru.enabled = d.enabled;
    ru.actions = d.actions;
    std::memcpy(ru.name, d.name, kAutomationNameCap);
    if (!rules.add_rule(ru)) return Outcome::fail(Err::TableFull, "rule table is full");
    return Outcome::at(id);
  }
  if (d.kind == AutoKind::Schedule) {
    if (sched.add_point(d.actions, d.point, d.days, d.once, id, d.name, d.enabled) < 0) {
      return Outcome::fail(Err::TableFull, "schedule table is full");
    }
    return Outcome::at(id);
  }
  for (std::uint8_t i = 0; i < d.actions.count; ++i) {
    if (timers.arm(id, true, d.name, d.actions.items[i], now_ms, now_epoch_s) < 0) {
      timers.cancel_owner(id);
      return Outcome::fail(Err::TableFull, "timer table is full");
    }
  }
  return Outcome::at(id);
}

// Is there room for this draft in the table it is headed for? Asked before an edit
// takes the old automation away: otherwise a replacement that does not fit deletes
// what it was meant to replace.
template <typename Engine, typename Sched, typename Timers>
bool has_room(const Engine& rules, const Sched& sched, const Timers& timers,
              const AutomationDraft& d, std::uint8_t id, bool keeps_its_row) {
  if (d.kind == AutoKind::Rule) return keeps_its_row || rules.rule_count() < Engine::capacity();
  if (d.kind == AutoKind::Schedule) return keeps_its_row || sched.active_count() < Sched::capacity();
  const std::size_t free = Timers::capacity() - timers.active_count() + timers.count_owner(id);
  return d.actions.count <= free;
}

template <typename Engine, typename Sched, typename Timers>
void drop(Engine& rules, Sched& sched, Timers& timers, std::uint8_t id) {
  rules.remove_by_id(id);
  sched.remove_by_id(id);
  timers.cancel_owner(id);
}

}  // namespace detail

template <typename Reg, typename Scenes, typename Groups, typename Engine, typename Sched,
          typename Timers, typename Reader>
Outcome automation_add(Reg& reg, const Scenes& scenes, const Groups& groups, Engine& rules,
                       Sched& sched, Timers& timers, IdSpace& ids, const Reader& r, int args,
                       std::uint32_t now_ms, std::uint64_t now_epoch_s, std::int32_t today = 0) {
  Outcome fail;
  detail::AutomationDraft d;
  if (!detail::parse_automation(reg, scenes, groups, r, args, today, d, fail)) return fail;

  if (!detail::has_room(rules, sched, timers, d, 0, false)) {
    return Outcome::fail(Err::TableFull, "that kind of automation has no room left");
  }
  detail::IdProbe<Engine, Sched, Timers> probe{&rules, &sched, &timers};
  const std::uint8_t id = ids.alloc(&detail::id_taken<Engine, Sched, Timers>, &probe);
  if (id == 0) return Outcome::fail(Err::TableFull, "no automation numbers left");
  return detail::place(rules, sched, timers, d, id, now_ms, now_epoch_s);
}

// Edit an automation in place. A rule keeps its cool-down and a schedule keeps the
// day it last ran, so editing one cannot make it fire again inside a window it has
// already served; the steps it was waiting on are taken back, since they belong to
// what the automation used to say.
template <typename Reg, typename Scenes, typename Groups, typename Engine, typename Sched,
          typename Timers, typename Reader>
Outcome automation_set(Reg& reg, const Scenes& scenes, const Groups& groups, Engine& rules,
                       Sched& sched, Timers& timers, IdSpace& ids, const Reader& r, int args,
                       std::uint32_t now_ms, std::uint64_t now_epoch_s, std::int32_t today = 0) {
  std::int64_t raw = 0;
  if (args < 0 || !detail::get_int(r, args, "id", raw) || raw < 1 || raw > 0xFF) {
    return Outcome::fail(Err::BadArgs, "id");
  }
  const auto id = static_cast<std::uint8_t>(raw);
  AutoKind was = AutoKind::Timer;
  if (!detail::find_kind(rules, sched, timers, id, was)) {
    return Outcome::fail(Err::NotFound, "no such automation");
  }

  Outcome fail;
  detail::AutomationDraft d;
  if (!detail::parse_automation(reg, scenes, groups, r, args, today, d, fail)) return fail;

  const bool in_place = d.kind == was && was != AutoKind::Timer;
  if (!detail::has_room(rules, sched, timers, d, id, in_place)) {
    return Outcome::fail(Err::TableFull, "no room for the new wording");
  }
  timers.cancel_owner(id);  // whatever it was waiting on belonged to the old wording
  if (d.kind == was && was == AutoKind::Rule) {
    Rule ru = d.rule;
    ru.enabled = d.enabled;
    ru.actions = d.actions;
    std::memcpy(ru.name, d.name, kAutomationNameCap);
    if (!rules.replace_by_id(id, ru)) return Outcome::fail(Err::NotFound, "no such automation");
    return Outcome::at(id);
  }
  if (d.kind == was && was == AutoKind::Schedule) {
    typename Sched::Schedule s = *sched.find_by_id(id);
    s.actions = d.actions;
    s.minute_of_day = d.point;
    s.weekdays = d.days;
    s.once_day = d.once;
    s.enabled = d.enabled;
    std::memcpy(s.name, d.name, kAutomationNameCap);
    if (!sched.replace_by_id(id, s)) return Outcome::fail(Err::BadArgs, "schedule");
    return Outcome::at(id);
  }
  // The kind changed, or it is a timer: it is a different thing now.
  detail::drop(rules, sched, timers, id);
  (void)ids;
  return detail::place(rules, sched, timers, d, id, now_ms, now_epoch_s);
}

template <typename Engine, typename Sched, typename Timers, typename Reader>
Outcome automation_del(Engine& rules, Sched& sched, Timers& timers, const Reader& r, int args) {
  std::int64_t raw = 0;
  if (args < 0 || !detail::get_int(r, args, "id", raw) || raw < 1 || raw > 0xFF) {
    return Outcome::fail(Err::BadArgs, "id");
  }
  const auto id = static_cast<std::uint8_t>(raw);
  AutoKind was = AutoKind::Timer;
  if (!detail::find_kind(rules, sched, timers, id, was)) {
    return Outcome::fail(Err::NotFound, "no such automation");
  }
  detail::drop(rules, sched, timers, id);
  return Outcome::done();
}

// A timer has no switch: it runs once and is gone, so "off" for it means delete.
template <typename Engine, typename Sched, typename Timers, typename Reader>
Outcome automation_enable(Engine& rules, Sched& sched, Timers& timers, const Reader& r, int args) {
  std::int64_t raw = 0;
  if (args < 0 || !detail::get_int(r, args, "id", raw) || raw < 1 || raw > 0xFF) {
    return Outcome::fail(Err::BadArgs, "id");
  }
  // The word on the wire is `on`, the same one every client and the protocol document
  // use. (`enabled` is what the automation itself carries inside add and set.)
  bool on = false;
  if (!r.get_bool(r.find(args, "on"), on)) {
    return Outcome::fail(Err::BadArgs, "on: true or false");
  }
  const auto id = static_cast<std::uint8_t>(raw);
  AutoKind was = AutoKind::Timer;
  if (!detail::find_kind(rules, sched, timers, id, was)) {
    return Outcome::fail(Err::NotFound, "no such automation");
  }
  if (was == AutoKind::Timer) {
    return Outcome::fail(Err::BadArgs, "a timer has no switch; cancel it instead");
  }
  if (was == AutoKind::Rule) {
    rules.enable(id, on);
  } else {
    sched.enable(id, on);
  }
  // Turning it off stops the steps it was already waiting on: a person who flips the
  // switch means "not this automation", not "not its next firing".
  if (!on) timers.cancel_owner(id);
  return Outcome::done();
}

// ---- scenes -----------------------------------------------------------------------------

namespace detail {
template <typename Reader>
bool scene_name(const Reader& r, int args, char* out, std::size_t cap, Outcome& fail) {
  if (args < 0 || !r.get_string(r.find(args, "name"), out, cap) || !core::valid_scene_name(out)) {
    fail = Outcome::fail(Err::BadArgs, "name: a-z 0-9 _, starts with a letter, max 23");
    return false;
  }
  return true;
}
}  // namespace detail

/** `scene.put {name, actions:[{entity, attr, value}…]}`: create or replace. Every action must name a
 *  writable attribute of a real device with a value that fits it; one attribute at most once. */
template <typename Reg, typename Scenes, typename Reader>
Outcome scene_put(const Reg& reg, Scenes& scenes, const Reader& r, int args) {
  Outcome fail;
  char name[kMaxNameChars + 2];
  if (!detail::scene_name(r, args, name, sizeof(name), fail)) return fail;
  const int list = r.find(args, "actions");
  if (list < 0 || !r.is(list, Reader::Type::Array) || r.count(list) < 1 ||
      static_cast<std::size_t>(r.count(list)) > Scenes::kMaxActions) {
    return Outcome::fail(Err::BadArgs, "actions: 1..8 items");
  }
  typename Scenes::Action acts[Scenes::kMaxActions];
  const std::size_t n = static_cast<std::size_t>(r.count(list));
  for (std::size_t i = 0; i < n; ++i) {
    const int item = r.at(list, static_cast<int>(i));
    char where[24];
    detail::say_at(where, sizeof(where), "actions", static_cast<unsigned>(i));
    const AttrState* st = nullptr;
    if (!detail::lookup(reg, r, item, false, acts[i].entity_id, acts[i].attr_id, st, fail, where)) return fail;
    if ((st->flags & hubproto::kFlagWritable) == 0) return Outcome::fail(Err::ReadOnly, "action: attribute is read-only");
    if (!to_value(read_scalar(r, r.find(item, "value")), st->value_type, acts[i].value)) {
      return Outcome::fail(Err::BadArgs, "action value does not fit the attribute");
    }
    for (std::size_t k = 0; k < i; ++k) {
      if (acts[k].entity_id == acts[i].entity_id && acts[k].attr_id == acts[i].attr_id) {
        return Outcome::fail(Err::BadArgs, "the same attribute twice");
      }
    }
  }
  if (scenes.put(name, acts, n) < 0) return Outcome::fail(Err::TableFull, "scene table is full");
  return Outcome::done();
}

/** `scene.del {name}`. `in_use(id)` says whether a schedule, timer or rule applies the scene: such a
 *  scene is kept (deleting it would leave them pointing at nothing). */
template <typename Scenes, typename Reader, typename InUse>
Outcome scene_del(Scenes& scenes, const Reader& r, int args, InUse&& in_use) {
  Outcome fail;
  char name[kMaxNameChars + 2];
  if (!detail::scene_name(r, args, name, sizeof(name), fail)) return fail;
  const auto* sc = scenes.find(name);
  if (sc == nullptr) return Outcome::fail(Err::NotFound, "no such scene");
  if (in_use(sc->id)) return Outcome::fail(Err::BadArgs, "scene is used by a schedule, timer or rule");
  scenes.remove(name);
  return Outcome::done();
}

/** Apply a scene by name (used by the app request and the console): an action whose target has since
 *  disappeared, become read-only or changed type is skipped. */
template <typename Reg, typename Scenes, typename Send>
typename Scenes::Applied apply_scene(const Reg& reg, const Scenes& scenes, const char* name, Send&& send) {
  return scenes.apply(name, [&](const typename Scenes::Action& a) {
    const auto* ent = reg.find(a.entity_id);
    if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) return false;
    for (std::uint8_t i = 0; i < ent->attr_count; ++i) {
      const AttrState& st = ent->attrs[i];
      if (st.attr_id != a.attr_id) continue;
      if ((st.flags & hubproto::kFlagWritable) == 0 || st.value_type != a.value.type) return false;
      return send(a.entity_id, a.attr_id, a.value);
    }
    return false;
  });
}

/** `scene.apply {name}`: send every action through `send(entity, attr, value) -> bool`. An action whose
 *  target has since disappeared, become read-only or changed type is skipped, not an error. */
template <typename Reg, typename Scenes, typename Reader, typename Send>
Outcome scene_apply(const Reg& reg, const Scenes& scenes, const Reader& r, int args, Send&& send) {
  Outcome fail;
  char name[kMaxNameChars + 2];
  if (!detail::scene_name(r, args, name, sizeof(name), fail)) return fail;
  const auto res = apply_scene(reg, scenes, name, send);
  if (!res.found) return Outcome::fail(Err::NotFound, "no such scene");
  return Outcome::counts(static_cast<std::int64_t>(res.sent), static_cast<std::int64_t>(res.skipped));
}

// ---- groups ----------------------------------------------------------------------------------

/** `group.put {id?, name?, visible, room?, icon?, members:[…]}` — create a group, or replace the
 *  one with that id (keeping the id, so keys pointing at it keep working). Every member must be a
 *  device with a writable on/off. A group the person can see must be named; one that belongs to a
 *  key (`visible: false`) has no name to give. `icon` is what the group is — the same purpose slug
 *  a device carries; a request that leaves it out keeps the icon the group already had (renaming a
 *  group must not take its picture away), and `null` or "" clears it. The id chosen goes back in
 *  `id`. */
template <typename Reg, typename Groups, typename Reader>
Outcome group_put(const Reg& reg, Groups& groups, const Reader& r, int args, std::uint8_t& id) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");

  std::int64_t want = 0;
  const bool replacing = r.find(args, "id") >= 0;
  if (replacing && (!detail::get_int(r, args, "id", want) || want < 1 || want > 0xFF)) {
    return Outcome::fail(Err::BadArgs, "id");
  }
  if (replacing && groups.find_by_id(static_cast<std::uint8_t>(want)) == nullptr) {
    return Outcome::fail(Err::NotFound, "no such group");
  }

  bool visible = true;
  const int vis = r.find(args, "visible");
  if (vis >= 0 && !r.get_bool(vis, visible)) return Outcome::fail(Err::BadArgs, "visible");

  // Sized by the rule below, not by the scene-name cap: 15 Cyrillic letters are 30 bytes, and a
  // short buffer would refuse a name with the very message that says it is allowed.
  char name[kMaxEntityNameBytes + 2] = {};
  const int nm = r.find(args, "name");
  if (nm >= 0 && !r.get_string(nm, name, sizeof(name))) return Outcome::fail(Err::BadArgs, "name");
  if (visible || name[0] != '\0') {
    if (!detail::valid_entity_name(name)) {
      return Outcome::fail(Err::BadArgs, "name: up to 15 characters, letters and spaces");
    }
  }

  char room[kMaxRoomNameBytes + 2] = {};
  const int rm = r.find(args, "room");
  if (rm >= 0) {
    if (!r.get_string(rm, room, sizeof(room))) return Outcome::fail(Err::BadArgs, "room");
    if (room[0] != '\0' && !detail::valid_entity_name(room)) {
      return Outcome::fail(Err::BadArgs, "room: up to 15 characters, letters and spaces");
    }
  }

  char icon[core::kMaxIconSlugBytes + 2] = {};
  const int ic = r.find(args, "icon");
  if (ic >= 0 && !r.is(ic, Reader::Type::Null)) {
    if (!r.get_string(ic, icon, sizeof(icon))) return Outcome::fail(Err::BadArgs, "icon");
    if (icon[0] != '\0' && !core::valid_icon_slug(icon)) {
      return Outcome::fail(Err::BadArgs, "icon: up to 15 characters, a-z 0-9 and -");
    }
  } else if (ic < 0 && replacing) {
    // Silence keeps what is there: the app sends the whole group back when it renames one or
    // changes its members, and a missing field must not quietly undo the picture.
    const auto* had = groups.find_by_id(static_cast<std::uint8_t>(want));
    if (had != nullptr && had->icon[0] != '\0') std::memcpy(icon, had->icon, std::strlen(had->icon));
  }

  const int list = r.find(args, "members");
  if (list < 0 || !r.is(list, Reader::Type::Array) || r.count(list) < 1 ||
      static_cast<std::size_t>(r.count(list)) > Groups::kMaxMembers) {
    return Outcome::fail(Err::BadArgs, "members: 1..8 devices");
  }
  std::uint16_t members[Groups::kMaxMembers];
  const std::size_t n = static_cast<std::size_t>(r.count(list));
  for (std::size_t i = 0; i < n; ++i) {
    std::int64_t e = 0;
    if (!r.get_i64(r.at(list, static_cast<int>(i)), e) || e < 0 || e > 0xFFFF) {
      return Outcome::fail(Err::BadArgs, "members: device ids");
    }
    members[i] = static_cast<std::uint16_t>(e);
    if (!detail::switchable(reg, members[i])) {
      return Outcome::fail(Err::BadArgs, "a member has no on/off switch");
    }
    for (std::size_t k = 0; k < i; ++k) {
      if (members[k] == members[i]) return Outcome::fail(Err::BadArgs, "the same device twice");
    }
  }

  // Where the group lives, when the request did not say: the room its members share. The group
  // takes their place in the grid, so it belongs beside what it replaced; members that live
  // apart (or a group nobody sees) get no room at all.
  if (rm < 0 && visible) {
    const char* shared = reg.room_of(members[0]);
    for (std::size_t i = 1; i < n && shared != nullptr; ++i) {
      const char* other = reg.room_of(members[i]);
      if (other == nullptr || std::strcmp(shared, other) != 0) shared = nullptr;
    }
    if (shared != nullptr && std::strlen(shared) < sizeof(room)) {
      std::memcpy(room, shared, std::strlen(shared));
    }
  }

  const int slot = groups.put(static_cast<std::uint8_t>(want), name, visible, room, members, n, icon);
  if (slot < 0) return Outcome::fail(Err::TableFull, "no room for another group");
  id = groups.id_at(slot);
  return Outcome::at(static_cast<std::int64_t>(id));
}

/** `group.del {id}`. `in_use(id)` says whether a remote's key switches this group: such a group is
 *  kept. A group that empties itself (its last device was unpaired) goes quietly — but a person
 *  pulling a group out from under a working key is told. */
template <typename Groups, typename Reader, typename InUse>
Outcome group_del(Groups& groups, const Reader& r, int args, InUse&& in_use) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t want = 0;
  if (!detail::get_int(r, args, "id", want) || want < 1 || want > 0xFF) {
    return Outcome::fail(Err::BadArgs, "id");
  }
  const auto id = static_cast<std::uint8_t>(want);
  if (groups.find_by_id(id) == nullptr) return Outcome::fail(Err::NotFound, "no such group");
  if (in_use(id)) return Outcome::fail(Err::BadArgs, "a remote switches this group");
  groups.remove(id);
  return Outcome::done();
}

/** `group.apply {id, op}` with op on | off | toggle. `known(entity, bool& on) -> bool` answers what
 *  the hub believes each member is doing (false = no value yet); `send(entity, attr, value) -> bool`
 *  dispatches. A member already in the target state is skipped, and so is one that has since gone. */
template <typename Reg, typename Groups, typename Reader, typename Known, typename Send>
Outcome group_apply(const Reg& reg, const Groups& groups, const Reader& r, int args, Known&& known,
                    Send&& send) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t want = 0;
  if (!detail::get_int(r, args, "id", want) || want < 1 || want > 0xFF) {
    return Outcome::fail(Err::BadArgs, "id");
  }
  const auto* g = groups.find_by_id(static_cast<std::uint8_t>(want));
  if (g == nullptr) return Outcome::fail(Err::NotFound, "no such group");

  char op[8];
  if (!r.get_string(r.find(args, "op"), op, sizeof(op))) {
    return Outcome::fail(Err::BadArgs, "op: on, off or toggle");
  }
  GroupOp what{};
  if (!std::strcmp(op, "on")) what = GroupOp::On;
  else if (!std::strcmp(op, "off")) what = GroupOp::Off;
  else if (!std::strcmp(op, "toggle")) what = GroupOp::Toggle;
  else return Outcome::fail(Err::BadArgs, "op: on, off or toggle");

  const bool target = group_target(*g, what, known);
  const hubproto::Value value = hubproto::Value::make_bool(target);
  const std::size_t sent = apply_group(*g, target, known, [&](std::uint16_t e) {
    return detail::switchable(reg, e) && send(e, kOnOffAttr, value);
  });
  return Outcome::counts(static_cast<std::int64_t>(sent),
                         static_cast<std::int64_t>(g->count - sent));
}

// ---- presence --------------------------------------------------------------------------------

/**
 * `presence.report {name, home}` — the phone says where its owner is.
 *
 * The phone is identified by its NAME, not by an entity id: the app asks the hub to
 * make it an entity, and the hub answers with the id it chose. So a phone that has
 * never been seen before works the same as one that is known.
 *
 * `home` is a boolean: true = the owner is home.
 */
template <typename Reader>
Outcome presence_report_parse(const Reader& r, int args, char* name, std::size_t name_cap, bool& home) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  if (!r.get_string(r.find(args, "name"), name, name_cap)) {
    return Outcome::fail(Err::BadArgs, "name");
  }
  if (name[0] == '\0') return Outcome::fail(Err::BadArgs, "name: empty");
  // "home" is a boolean. A number is accepted too (0/1), because some clients
  // send numbers where a boolean belongs.
  const int h = r.find(args, "home");
  if (!r.get_bool(h, home)) {
    std::int64_t v = 0;
    if (!r.get_i64(h, v) || (v != 0 && v != 1)) {
      return Outcome::fail(Err::BadArgs, "home: true or false");
    }
    home = (v == 1);
  }
  return Outcome::done();
}

/** `presence.list` — nothing to parse; the caller answers with the table. */
template <typename Reader>
Outcome presence_list_parse(const Reader& r, int args) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  return Outcome::done();
}

/**
 * `presence.remove {entity}` — the person removed the phone in the app.
 * The caller removes it from the table.
 */
template <typename Reader>
Outcome presence_remove_parse(const Reader& r, int args, std::int64_t& entity) {
  if (args < 0 || !r.get_i64(r.find(args, "entity"), entity) || entity < 0 || entity > 0xFFFF) {
    return Outcome::fail(Err::BadArgs, "entity");
  }
  return Outcome::done();
}

// ---- location --------------------------------------------------------------------------------

/** `location.set {lat, lon}` (degrees, north/east positive). The caller stores it. */
template <typename Reader>
Outcome location_parse(const Reader& r, int args, double& lat, double& lon) {
  if (args < 0 || !r.get_double(r.find(args, "lat"), lat) || !r.get_double(r.find(args, "lon"), lon)) {
    return Outcome::fail(Err::BadArgs, "lat and lon: numbers");
  }
  if (!(lat >= -90.0 && lat <= 90.0) || !(lon >= -180.0 && lon <= 180.0)) {
    return Outcome::fail(Err::BadArgs, "lat -90..90, lon -180..180");
  }
  return Outcome::done();
}

// ---- Wi-Fi ------------------------------------------------------------------------------------

/** `wifi.set {ssid, password}` ("" = an open network). The caller applies it as a trial (WifiTrial). */
template <typename Reader>
Outcome wifi_parse(const Reader& r, int args, char* ssid, std::size_t ssid_cap, char* password, std::size_t pass_cap) {
  if (args < 0 || !r.get_string(r.find(args, "ssid"), ssid, ssid_cap)) return Outcome::fail(Err::BadArgs, "ssid");
  if (!r.get_string(r.find(args, "password"), password, pass_cap)) return Outcome::fail(Err::BadArgs, "password");
  const char* why = nullptr;
  if (!core::wifi_credentials_valid(ssid, password, &why)) return Outcome::fail(Err::BadArgs, why != nullptr ? why : "credentials");
  return Outcome::done();
}

/** A token the hub accepts: 8..kMaxToken printable ASCII characters without spaces (what `webtoken` checks). */
inline bool token_valid(const char* t) noexcept {
  if (t == nullptr) return false;
  const std::size_t n = std::strlen(t);
  if (n < 8 || n > kMaxToken) return false;
  for (std::size_t i = 0; i < n; ++i) {
    if (t[i] < 0x21 || t[i] > 0x7E) return false;
  }
  return true;
}

/** `setup.apply {ssid, password, token}`: the home network and the app's long-term token, in one request,
 *  from a client that authenticated with the setup code. The caller saves both and applies the network. */
template <typename Reader>
Outcome setup_parse(const Reader& r, int args, char* ssid, std::size_t ssid_cap, char* password, std::size_t pass_cap,
                    char* token, std::size_t token_cap) {
  const Outcome wifi = wifi_parse(r, args, ssid, ssid_cap, password, pass_cap);
  if (!wifi.ok) return wifi;
  if (!r.get_string(r.find(args, "token"), token, token_cap) || !token_valid(token)) {
    return Outcome::fail(Err::BadArgs, "token: 8..64 printable characters");
  }
  return Outcome::done();
}

// ---- Zigbee chip operations: pair, unpair, identify ----------------------------------------
//
// These do not change anything on the brain: they validate the request and say which
// chip-meta command to send (a COMMAND to the chip's self entity, attr = the op, u16 = the
// argument; mirrored in zigbee-c6 handle_meta). The caller publishes it, exactly as the
// console does. Fire-and-forget: the answer says "sent", the result shows up as an entity
// appearing (pair) or going away (unpair), or a device blinking (identify).

// The op codes are the wire ones (hubproto::kChipMeta*): one definition, so the
// brain and the co-processor cannot drift apart.
inline constexpr std::uint8_t kMetaPair     = hubproto::kChipMetaPair;
inline constexpr std::uint8_t kMetaUnpair   = hubproto::kChipMetaUnpair;
inline constexpr std::uint8_t kMetaIdentify = hubproto::kChipMetaIdentify;
inline constexpr std::int64_t kDefaultPairSeconds = 180;
inline constexpr std::int64_t kMaxPairSeconds = 254;  // ZigBee permit-join is one byte, 255 = forever

struct ChipMeta {
  Outcome out;
  std::uint8_t chip = 0;
  std::uint8_t attr = 0;
  std::uint16_t arg = 0;
};

/** `pair {seconds?}`: open the Zigbee network for joining (1..254 s, default 180). */
template <typename Reader>
ChipMeta pair_meta(const Reader& r, int args, std::uint8_t zigbee_chip) {
  std::int64_t sec = kDefaultPairSeconds;
  if (args >= 0 && r.find(args, "seconds") >= 0) {
    if (!detail::get_int(r, args, "seconds", sec) || sec < 1 || sec > kMaxPairSeconds) {
      return {Outcome::fail(Err::BadArgs, "seconds: 1..254"), 0, 0, 0};
    }
  }
  return {Outcome::done(), zigbee_chip, kMetaPair, static_cast<std::uint16_t>(sec)};
}

/** `unpair {entity}` / `identify {entity}`: a device on the Zigbee chip (not a chip, not a Matter mirror).
 *
 * Both also work for a Matter device — the hub's own commissioner sends the Identify
 * command and takes the device out of the fabric — so the Matter chip is passed as
 * well (0 = there is none). The caller routes by the chip the answer names.
 */
template <typename Reg, typename Reader>
ChipMeta device_meta(const Reg& reg, const Reader& r, int args, std::uint8_t attr,
                      std::uint8_t zigbee_chip, std::uint8_t matter_chip = 0) {
  std::int64_t e = 0;
  if (args < 0 || !detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    return {Outcome::fail(Err::BadArgs, "entity"), 0, 0, 0};
  }
  const auto* ent = reg.find(static_cast<std::uint16_t>(e));
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    return {Outcome::fail(Err::NotFound, "no such entity"), 0, 0, 0};
  }
  if (ent->chip_id != zigbee_chip) {
    const bool matter_op = attr == kMetaIdentify || attr == kMetaUnpair;
    if (matter_op && matter_chip != 0 && ent->chip_id == matter_chip) {
      return {Outcome::done(), matter_chip, attr, static_cast<std::uint16_t>(e)};
    }
    return {Outcome::fail(Err::BadArgs, "not a Zigbee device"), 0, 0, 0};
  }
  return {Outcome::done(), zigbee_chip, attr, static_cast<std::uint16_t>(e)};
}

// ---- firmware update (OTA) -----------------------------------------------------------------
//
// `ota.start` and `ota.status`: updating a co-processor over the UART link (docs/ota.md).
// The hub downloads the image and streams it to the chip; the app only asks for it and
// watches the progress.

inline constexpr std::uint8_t kOtaChipZigbee = 0x01;  // the Zigbee C6
inline constexpr std::uint8_t kOtaChipThread = 0x02;  // the Thread/Matter C6
inline constexpr std::size_t kMaxOtaUrlChars = 255;
inline constexpr std::size_t kSha256HexChars = 64;

/** The chip an update may target: 1 (Zigbee) or 2 (Thread). */
inline bool ota_chip_valid(std::int64_t chip) noexcept {
  return chip == static_cast<std::int64_t>(kOtaChipZigbee) || chip == static_cast<std::int64_t>(kOtaChipThread);
}

/** The image must come over HTTP(S). */
inline bool ota_url_valid(const char* url) noexcept {
  if (url == nullptr) return false;
  const std::size_t n = std::strlen(url);
  if (n == 0 || n > kMaxOtaUrlChars) return false;
  return std::strncmp(url, "http://", 7) == 0 || std::strncmp(url, "https://", 8) == 0;
}

/** The digest of the image: exactly 64 hex characters. */
inline bool sha256_hex_valid(const char* s) noexcept {
  if (s == nullptr) return false;
  if (std::strlen(s) != kSha256HexChars) return false;
  for (std::size_t i = 0; i < kSha256HexChars; ++i) {
    const char c = s[i];
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!hex) return false;
  }
  return true;
}

struct OtaRequest {
  std::uint8_t chip = 0;
  char url[kMaxOtaUrlChars + 1] = {};
  char sha256[kSha256HexChars + 1] = {};
};

/** `ota.start {chip, url, sha256}`: what to update and with which image. The caller starts the
 *  job and answers busy if one is already running. */
template <typename Reader>
Outcome ota_start_parse(const Reader& r, int args, OtaRequest& out) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  std::int64_t chip = 0;
  if (!detail::get_int(r, args, "chip", chip) || !ota_chip_valid(chip)) {
    return Outcome::fail(Err::BadArgs, "chip: 1 (zigbee) or 2 (thread)");
  }
  out.chip = static_cast<std::uint8_t>(chip);
  if (!r.get_string(r.find(args, "url"), out.url, sizeof(out.url)) || !ota_url_valid(out.url)) {
    return Outcome::fail(Err::BadArgs, "url: http:// or https://");
  }
  if (!r.get_string(r.find(args, "sha256"), out.sha256, sizeof(out.sha256)) || !sha256_hex_valid(out.sha256)) {
    return Outcome::fail(Err::BadArgs, "sha256: 64 hex characters");
  }
  return Outcome::done();
}

// ---- Matter commissioning -------------------------------------------------------------------
//
// `matter.commission {kind, payload}`: the bytes the phone read from a Matter device over
// Bluetooth. The phone does not interpret them any further — the hub's Matter stack does —
// so the validator only checks that they are the shape the kind promises:
//   kind 0 — the commissioning service data (7 bytes: version, discriminator, setup hash);
//   kind 1 — the enhanced advertisement (the whole onboarding payload);
//   kind 2 — the payload of a QR code (11 bytes, packed as CHIP packs them).
//
// The caller sends them to the Matter chip and answers "started"; how the attempt goes is
// reported later as a `matter` event.

inline constexpr std::size_t kMatterServiceBytes = 7;     // the service data 0xFFF6
inline constexpr std::size_t kMatterOnboardingBytes = 11;  // the smallest onboarding payload

struct MatterRequest {
  Outcome out;
  std::uint8_t kind = 0;
  std::uint8_t len = 0;
  std::uint8_t bytes[hubproto::kMatterMaxPayload] = {};
};

namespace detail {

inline int hex_value(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace detail

template <typename Reader>
MatterRequest matter_commission_parse(const Reader& r, int args) {
  MatterRequest req;
  if (args < 0) {
    req.out = Outcome::fail(Err::BadArgs, "args");
    return req;
  }
  std::int64_t kind = 0;
  if (!detail::get_int(r, args, "kind", kind) || kind < 0 ||
      kind > static_cast<std::int64_t>(hubproto::kMatterKindQr)) {
    req.out = Outcome::fail(Err::BadArgs, "kind: 0 (service data), 1 (advertisement) or 2 (QR)");
    return req;
  }
  req.kind = static_cast<std::uint8_t>(kind);

  char hex[2 * hubproto::kMatterMaxPayload + 1] = {};
  if (!r.get_string(r.find(args, "payload"), hex, sizeof(hex))) {
    req.out = Outcome::fail(Err::BadArgs, "payload");
    return req;
  }
  const std::size_t n = std::strlen(hex);
  if (n == 0 || n % 2 != 0) {
    req.out = Outcome::fail(Err::BadArgs, "payload: hex bytes");
    return req;
  }
  for (std::size_t i = 0; i < n; i += 2) {
    const int hi = detail::hex_value(hex[i]);
    const int lo = detail::hex_value(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      req.out = Outcome::fail(Err::BadArgs, "payload: hex bytes");
      return req;
    }
    req.bytes[i / 2] = static_cast<std::uint8_t>((hi << 4) | lo);
  }
  req.len = static_cast<std::uint8_t>(n / 2);

  if (req.kind == hubproto::kMatterKindService && req.len != kMatterServiceBytes) {
    req.out = Outcome::fail(Err::BadArgs, "payload: 7 bytes of service data");
    return req;
  }
  if (req.kind != hubproto::kMatterKindService && req.len < kMatterOnboardingBytes) {
    req.out = Outcome::fail(Err::BadArgs, "payload: at least 11 bytes");
    return req;
  }
  req.out = Outcome::done();
  return req;
}

// ---- matter.share -------------------------------------------------------------------

struct MatterShareRequest {
  Outcome out;
  std::uint16_t seconds = 300;  // commissioning window duration
};

template <typename Reader>
MatterShareRequest matter_share_parse(const Reader& r, int args) noexcept {
  MatterShareRequest req;
  std::int64_t seconds = 300;
  if (args >= 0) {
    // `seconds` is optional; default 300.
    if (r.find(args, "seconds") >= 0) {
      if (!detail::get_int(r, args, "seconds", seconds) ||
          seconds < hubproto::kMatterShareMinSeconds ||
          seconds > hubproto::kMatterShareMaxSeconds) {
        req.out = Outcome::fail(Err::BadArgs, "seconds: 1..900");
        return req;
      }
    }
  }
  req.seconds = static_cast<std::uint16_t>(seconds);
  req.out = Outcome::done();
  return req;
}

// ---- access: the app token and the relay ----------------------------------------------------

inline constexpr std::size_t kMaxRelayUrlChars = 255;
inline constexpr std::size_t kMaxRelaySecretChars = 63;

/** The relay is reached over a WebSocket (the console takes wss://relay.example.com:9090/tunnel/my-hub);
 *  http(s) is accepted too, for a relay that fronts it. */
inline bool relay_url_valid(const char* url) noexcept {
  if (url == nullptr) return false;
  const std::size_t n = std::strlen(url);
  if (n == 0 || n > kMaxRelayUrlChars) return false;
  return std::strncmp(url, "wss://", 6) == 0 || std::strncmp(url, "ws://", 5) == 0 ||
         std::strncmp(url, "https://", 8) == 0 || std::strncmp(url, "http://", 7) == 0;
}

struct RelayRequest {
  char url[kMaxRelayUrlChars + 1] = {};
  char secret[kMaxRelaySecretChars + 1] = {};
};

/** `access.token.set {token}`: the same rule as the `webtoken` console command. The caller saves
 *  it and restarts the app server, so the client has to reconnect with the new token. */
template <typename Reader>
Outcome access_token_parse(const Reader& r, int args, char* token, std::size_t cap) {
  if (args < 0 || !r.get_string(r.find(args, "token"), token, cap) || !token_valid(token)) {
    return Outcome::fail(Err::BadArgs, "token: 8..64 printable characters");
  }
  return Outcome::done();
}

/** `access.relay.set {url, secret}`: the remote-access relay, like the `relay` console command.
 *
 * The secret may be left out: a hub that was flashed with a secret of its own (the
 * receiver of the box never types one) uses the one in its firmware instead. */
template <typename Reader>
Outcome access_relay_parse(const Reader& r, int args, RelayRequest& out) {
  if (args < 0) return Outcome::fail(Err::BadArgs, "args");
  if (!r.get_string(r.find(args, "url"), out.url, sizeof(out.url)) || !relay_url_valid(out.url)) {
    return Outcome::fail(Err::BadArgs, "url: ws://, wss://, http:// or https://");
  }
  const int s = r.find(args, "secret");
  if (s >= 0) {
    if (!r.get_string(s, out.secret, sizeof(out.secret))) {
      return Outcome::fail(Err::BadArgs, "secret");
    }
  } else {
    out.secret[0] = '\0';
  }
  return Outcome::done();
}

// `device.ota {entity, url, sha256}`: the firmware of a Zigbee device. The hub
// fetches the .ota file over HTTP and pushes it to the coordinator, which serves
// it to the device over the OTA Upgrade cluster.
inline constexpr std::size_t kMaxDeviceOtaUrl = 256;

struct DeviceOta {
  Outcome out;
  std::uint16_t entity = 0;
  char url[kMaxDeviceOtaUrl] = {};
  char sha256[65] = {};
};

template <typename Reg, typename Reader>
DeviceOta device_ota_meta(const Reg& reg, const Reader& r, int args, std::uint8_t zigbee_chip) {
  std::int64_t e = 0;
  if (args < 0 || !detail::get_int(r, args, "entity", e) || e < 0 || e > 0xFFFF) {
    return {Outcome::fail(Err::BadArgs, "entity"), 0, {}, {}};
  }
  const auto* ent = reg.find(static_cast<std::uint16_t>(e));
  if (ent == nullptr || ent->device_type == hubproto::DeviceType::Chip) {
    return {Outcome::fail(Err::NotFound, "no such entity"), 0, {}, {}};
  }
  if (ent->chip_id != zigbee_chip) {
    return {Outcome::fail(Err::BadArgs, "not a Zigbee device"), 0, {}, {}};
  }
  DeviceOta d{};
  if (!r.get_string(r.find(args, "url"), d.url, sizeof(d.url)) || d.url[0] == '\0') {
    return {Outcome::fail(Err::BadArgs, "url"), 0, {}, {}};
  }
  if (std::strncmp(d.url, "http://", 7) != 0 && std::strncmp(d.url, "https://", 8) != 0) {
    return {Outcome::fail(Err::BadArgs, "url must be http(s)"), 0, {}, {}};
  }
  if (!r.get_string(r.find(args, "sha256"), d.sha256, sizeof(d.sha256)) ||
      std::strlen(d.sha256) != 64) {
    return {Outcome::fail(Err::BadArgs, "sha256"), 0, {}, {}};
  }
  for (std::size_t i = 0; i < 64; ++i) {
    const char c = d.sha256[i];
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!hex) return {Outcome::fail(Err::BadArgs, "sha256"), 0, {}, {}};
  }
  d.entity = static_cast<std::uint16_t>(e);
  d.out = Outcome::done();
  return d;
}

}  // namespace core::app
