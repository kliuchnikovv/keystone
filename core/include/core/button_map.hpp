// ButtonMap: what each press of a physical remote does.
//
// A button entity (SPEC §6.1, device_type = button) reports one attribute, `event`, as a pulse:
// STATE(event=N), then STATE(event=0) 0.4 s later. This table says what the hub should do about
// each of those codes — "the top button toggles the plug", "a double press runs the night scene" —
// and remembers which codes the device has actually been heard to send.
//
// It stores and persists; it knows neither the registry nor the dispatcher. The caller decides
// what a valid target is and sends the commands, exactly as SceneTable leaves applying to its
// caller.
//
// Two kinds of gesture, and the difference matters:
//   - native   — what the device sends itself (On, Off, Press, Up, Down, Hold). What a given
//                remote has is not in its declaration (the wire only says "it has `event`"), so
//                it is learned: `note_seen` records each code as it arrives.
//   - derived  — Double and Triple, which the hub counts out of repeated native presses. A device
//                may also send a native Double; then it is in `seen` and nothing is synthesized.
//
// Two invariants, both because Zigbee binds a whole (endpoint, cluster) and a directly bound
// remote acts on its first press, before the hub could count a second one:
//   1. a direct binding excludes a *synthesized* Double/Triple (a native one is fine);
//   2. a direct binding and functions on native gestures exclude each other, symmetrically —
//      otherwise the table would hold rows that are stored and never run.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/endian.hpp"
#include "core/scene_table.hpp"  // kSceneTarget
#include "core/group_table.hpp"
#include "hubproto/attrs.hpp"
#include "hubproto/payload.hpp"

namespace core {

enum class Gesture : std::uint8_t { On, Off, Press, Up, Down, Hold, Double, Triple };
inline constexpr std::size_t kGestures = 8;

/** The wire's event code for a gesture. */
inline hubproto::attr::ButtonEvent event_of(Gesture g) noexcept {
  using E = hubproto::attr::ButtonEvent;
  switch (g) {
    case Gesture::On: return E::On;
    case Gesture::Off: return E::Off;
    case Gesture::Press: return E::Press;
    case Gesture::Up: return E::Up;
    case Gesture::Down: return E::Down;
    case Gesture::Hold: return E::Hold;
    case Gesture::Double: return E::Double;
    case Gesture::Triple: return E::Triple;
  }
  return E::Idle;
}

/** The gesture an event code names. False for Idle (the pulse coming back) and for Release,
 *  which terminates a hold rather than being something to assign. */
inline bool gesture_of(hubproto::attr::ButtonEvent ev, Gesture& out) noexcept {
  using E = hubproto::attr::ButtonEvent;
  switch (ev) {
    case E::On: out = Gesture::On; return true;
    case E::Off: out = Gesture::Off; return true;
    case E::Press: out = Gesture::Press; return true;
    case E::Up: out = Gesture::Up; return true;
    case E::Down: out = Gesture::Down; return true;
    case E::Hold: out = Gesture::Hold; return true;
    case E::Double: out = Gesture::Double; return true;
    case E::Triple: out = Gesture::Triple; return true;
    case E::Idle:
    case E::Release: return false;
  }
  return false;
}

/** The hub owns the gesture vocabulary, because the hub is what rejects a bad name; the app
 *  mirrors these spellings. Human wording ("the top button, held") is the app's business. */
inline const char* gesture_name(Gesture g) noexcept {
  switch (g) {
    case Gesture::On: return "on";
    case Gesture::Off: return "off";
    case Gesture::Press: return "press";
    case Gesture::Up: return "up";
    case Gesture::Down: return "down";
    case Gesture::Hold: return "hold";
    case Gesture::Double: return "double";
    case Gesture::Triple: return "triple";
  }
  return "";
}

inline bool gesture_from_name(const char* s, Gesture& out) noexcept {
  if (s == nullptr) return false;
  for (std::uint8_t i = 0; i < kGestures; ++i) {
    const auto g = static_cast<Gesture>(i);
    if (std::strcmp(s, gesture_name(g)) == 0) {
      out = g;
      return true;
    }
  }
  return false;
}

/** Everything the device sends itself. Double and Triple may be either (see the header note). */
inline bool is_native_gesture(Gesture g) noexcept {
  return g != Gesture::Double && g != Gesture::Triple;
}

/** The bit `seen` carries for an event code. 0 for codes that are not gestures. */
inline std::uint16_t seen_bit(hubproto::attr::ButtonEvent ev) noexcept {
  Gesture g{};
  if (!gesture_of(ev, g)) return 0;
  return static_cast<std::uint16_t>(1u << static_cast<std::uint8_t>(g));
}

/** What a gesture does. `Set` carries a value; `Toggle`, `DimUp` and `DimDown` carry only the
 *  target; `Scene` carries the reserved scene target and the scene's stable id in `attr`. */
enum class Op : std::uint8_t { None = 0, Set = 1, Toggle = 2, DimUp = 3, DimDown = 4, Scene = 5 };
inline constexpr std::uint8_t kOpMax = 5;

template <std::size_t MaxButtons = 8>
class ButtonMap {
 public:
  static constexpr std::uint16_t kMagic = 0x424D;  // 'BM'
  static constexpr std::uint8_t kVersion = 2;
  // v1 had no `bound_group`: a key could only be bound straight to one device.
  static constexpr std::uint8_t kVersionNoGroup = 1;
  static constexpr std::size_t kHeaderSize = 6;    // magic u16, version u8, pad u8, count u16
  static constexpr std::size_t kBindingWire = 10;  // op u8, entity u16, attr u8, value(type u8, len u8, raw[4])
  static constexpr std::size_t kButtonHead = 7;    // entity u16, seen u16, bound_to u16, bound_group u8
  static constexpr std::size_t kButtonHeadV1 = 6;
  static constexpr std::size_t kButtonWire = kButtonHead + kGestures * kBindingWire;    // 87
  static constexpr std::size_t kButtonWireV1 = kButtonHeadV1 + kGestures * kBindingWire;  // 86
  static constexpr std::size_t kMaxButtons = MaxButtons;

  struct Binding {
    Op op = Op::None;
    std::uint16_t entity = 0;
    std::uint8_t attr = 0;
    hubproto::Value value{};
  };

  struct Button {
    bool active = false;
    std::uint16_t entity_id = 0;
    std::uint16_t seen = 0;      // which event codes this device has been heard to send
    std::uint16_t bound_to = 0;  // directly bound to this device, 0 = not bound
    // A direct binding to a whole group: `bound_to` is kGroupTarget and this is the group's
    // id. The radio switches every member itself, so one key still works with the hub down.
    std::uint8_t bound_group = 0;
    Binding gestures[kGestures] = {};
  };

  enum class Err : std::uint8_t {
    Ok,
    Full,
    NoButton,
    BoundExcludesSynth,    // the remote is bound; the hub cannot count presses for it
    BoundExcludesActions,  // the remote is bound; the hub runs nothing for it
    ActionsExcludeBound,   // its gestures carry functions; binding would silence them
  };

  Err set(std::uint16_t button, Gesture g, const Binding& b) noexcept {
    Button* e = slot_for(button);
    if (e == nullptr) return Err::Full;
    if (e->bound_to != 0) {
      // A synthesized gesture cannot happen at all on a bound remote; a native one could, but the
      // hub runs nothing for a bound remote, so storing a function would be a lie either way.
      if (!is_native_gesture(g) && (e->seen & gesture_bit(g)) == 0) return Err::BoundExcludesSynth;
      return Err::BoundExcludesActions;
    }
    e->gestures[static_cast<std::size_t>(g)] = b;
    return Err::Ok;
  }

  Err bind(std::uint16_t button, std::uint16_t target) noexcept {
    Button* e = slot_for(button);
    if (e == nullptr) return Err::Full;
    if (any_action(*e)) return Err::ActionsExcludeBound;
    e->bound_to = target;
    e->bound_group = 0;
    return Err::Ok;
  }

  /** Bind the remote straight to a group: the radio switches every member, hub or no hub. */
  Err bind_group(std::uint16_t button, std::uint8_t group) noexcept {
    if (group == 0) return Err::NoButton;
    Button* e = slot_for(button);
    if (e == nullptr) return Err::Full;
    if (any_action(*e)) return Err::ActionsExcludeBound;
    e->bound_to = kGroupTarget;
    e->bound_group = group;
    return Err::Ok;
  }

  /** The group this remote is bound straight to, or 0 when it is bound to a device or free. */
  std::uint8_t bound_group(std::uint16_t button) const noexcept {
    const Button* e = find(button);
    if (e == nullptr || e->bound_to != kGroupTarget) return 0;
    return e->bound_group;
  }

  void unbind(std::uint16_t button) noexcept {
    Button* e = find_mut(button);
    if (e != nullptr) {
      e->bound_to = 0;
      e->bound_group = 0;
    }
  }

  bool clear(std::uint16_t button, Gesture g) noexcept {
    Button* e = find_mut(button);
    if (e == nullptr) return false;
    Binding& b = e->gestures[static_cast<std::size_t>(g)];
    if (b.op == Op::None) return false;
    b = Binding{};
    return true;
  }

  /** The button entity itself is gone (unpaired, or its chip dropped it). */
  bool forget(std::uint16_t button) noexcept {
    Button* e = find_mut(button);
    if (e == nullptr) return false;
    reset(*e);
    return true;
  }

  /** A device is gone for good (unpaired): drop every gesture that pointed at it and any
   *  direct binding to it. Entity ids are recycled — a Zigbee device gets its id back on a
   *  re-pair, a Matter id goes to the next node that joins — so a row left pointing at a dead
   *  id would eventually switch a different device. True when something changed. */
  bool forget_target(std::uint16_t device) noexcept {
    if (device == 0) return false;
    bool changed = false;
    for (Button& e : items_) {
      if (!e.active) continue;
      if (e.bound_to == device) {
        e.bound_to = 0;
        changed = true;
      }
      for (Binding& b : e.gestures) {
        if (b.op == Op::None || b.op == Op::Scene || b.entity != device) continue;
        b.op = Op::None;
        b.entity = 0;
        b.attr = 0;
        b.value = hubproto::Value{};
        changed = true;
      }
    }
    return changed;
  }

  /** Does any button apply this scene? Scene ids are reused, so a scene a button runs must not
   *  be deleted out from under it — the same rule schedules, timers and rules already have. */
  bool uses_scene(std::uint8_t scene_id) const noexcept {
    for (const Button& e : items_) {
      if (!e.active) continue;
      for (const Binding& b : e.gestures) {
        if (b.op == Op::Scene && b.attr == scene_id) return true;
      }
    }
    return false;
  }

  /** A group is gone for good: every key that switched it stops doing anything. Group ids are
   *  handed out again, so a key left pointing at a dead id would switch the next group made. */
  bool forget_group(std::uint8_t group_id) noexcept {
    bool changed = false;
    for (Button& e : items_) {
      if (!e.active) continue;
      if (e.bound_to == kGroupTarget && e.bound_group == group_id) {
        e.bound_to = 0;
        e.bound_group = 0;
        changed = true;
      }
      for (Binding& b : e.gestures) {
        if (b.entity != kGroupTarget || b.attr != group_id || b.op == Op::None) continue;
        b = Binding{};
        changed = true;
      }
    }
    return changed;
  }

  /** Does any key switch this group? A group a key points at must not be deleted: the key
   *  stores the id, and the next group made would inherit it. */
  bool uses_group(std::uint8_t group_id) const noexcept {
    for (const Button& e : items_) {
      if (!e.active) continue;
      if (e.bound_to == kGroupTarget && e.bound_group == group_id) return true;
      for (const Binding& b : e.gestures) {
        if ((b.op == Op::Toggle || b.op == Op::Set) && b.entity == kGroupTarget &&
            b.attr == group_id) {
          return true;
        }
      }
    }
    return false;
  }

  /** Record that this device sent that code. True when it is news. */
  bool note_seen(std::uint16_t button, hubproto::attr::ButtonEvent ev) noexcept {
    const std::uint16_t bit = seen_bit(ev);
    if (bit == 0) return false;
    Button* e = slot_for(button);
    if (e == nullptr) return false;
    if ((e->seen & bit) != 0) return false;
    e->seen = static_cast<std::uint16_t>(e->seen | bit);
    return true;
  }

  const Button* find(std::uint16_t button) const noexcept {
    for (const Button& e : items_) {
      if (e.active && e.entity_id == button) return &e;
    }
    return nullptr;
  }

  const Button* get(std::size_t slot) const noexcept {
    if (slot >= MaxButtons || !items_[slot].active) return nullptr;
    return &items_[slot];
  }

  std::size_t active_count() const noexcept {
    std::size_t n = 0;
    for (const Button& e : items_) {
      if (e.active) ++n;
    }
    return n;
  }

  /** The one device this remote has charge of, or 0 when it has none or several. A scene is not
   *  a device, so a gesture that runs one leaves the remote without a sole target. */
  std::uint16_t sole_target(std::uint16_t button) const noexcept {
    const Button* e = find(button);
    if (e == nullptr) return 0;
    // A group is not a device: a remote bound to one belongs in the room, not in a device's
    // menu, so it has no sole target.
    if (e->bound_to == kGroupTarget) return 0;
    if (e->bound_to != 0) return e->bound_to;
    std::uint16_t only = 0;
    for (const Binding& b : e->gestures) {
      if (b.op == Op::None) continue;
      if (b.op == Op::Scene || b.entity == kSceneTarget) return 0;
      if (only == 0) {
        only = b.entity;
      } else if (only != b.entity) {
        return 0;
      }
    }
    return only;
  }

  /** True while this remote is bound straight to a device. Such a remote acts on the device
   *  itself, so the hub neither counts its repeats nor runs anything for it. */
  bool is_bound(std::uint16_t button) const noexcept {
    const Button* e = find(button);
    return e != nullptr && e->bound_to != 0;
  }

  bool has_native_actions(std::uint16_t button) const noexcept {
    const Button* e = find(button);
    if (e == nullptr) return false;
    for (std::uint8_t i = 0; i < kGestures; ++i) {
      if (is_native_gesture(static_cast<Gesture>(i)) && e->gestures[i].op != Op::None) return true;
    }
    return false;
  }

  /** True while a Double or Triple is configured — the only case in which the hub may delay a
   *  single press to see whether a second one follows (spec §6.3). */
  bool wants_synthesis(std::uint16_t button) const noexcept {
    const Button* e = find(button);
    if (e == nullptr) return false;
    return e->gestures[static_cast<std::size_t>(Gesture::Double)].op != Op::None ||
           e->gestures[static_cast<std::size_t>(Gesture::Triple)].op != Op::None;
  }

  void clear_all() noexcept {
    for (std::size_t i = 0; i < MaxButtons; ++i) reset(items_[i]);
  }

  std::size_t serialized_size() const noexcept {
    return kHeaderSize + active_count() * kButtonWire;
  }

  /** Bytes written, or 0 when `cap` is too small. */
  std::size_t save(void* out, std::size_t cap) const noexcept {
    if (out == nullptr || cap < serialized_size()) return 0;
    auto* p = static_cast<std::uint8_t*>(out);
    detail::put_u16_le(p, kMagic);
    p[2] = kVersion;
    p[3] = 0;
    detail::put_u16_le(p + 4, static_cast<std::uint16_t>(active_count()));
    std::size_t off = kHeaderSize;
    for (const Button& e : items_) {
      if (!e.active) continue;
      detail::put_u16_le(p + off, e.entity_id);
      detail::put_u16_le(p + off + 2, e.seen);
      detail::put_u16_le(p + off + 4, e.bound_to);
      p[off + 6] = e.bound_group;
      off += kButtonHead;
      for (const Binding& b : e.gestures) {
        p[off] = static_cast<std::uint8_t>(b.op);
        detail::put_u16_le(p + off + 1, b.entity);
        p[off + 3] = b.attr;
        p[off + 4] = static_cast<std::uint8_t>(b.value.type);
        p[off + 5] = b.value.len;
        std::memcpy(p + off + 6, b.value.raw, 4);
        off += kBindingWire;
      }
    }
    return off;
  }

  /** Replace every button with those in the buffer. All-or-nothing: a corrupt or oversized
   *  buffer changes nothing and returns false. */
  bool load(const void* in, std::size_t len) noexcept {
    if (in == nullptr || len < kHeaderSize) return false;
    const auto* p = static_cast<const std::uint8_t*>(in);
    if (detail::get_u16_le(p) != kMagic) return false;
    // A hub that has been updated reads what the one before it wrote: a key bound straight to
    // a device must not come back unbound, or the lamp it switches stops switching.
    const bool has_group = p[2] == kVersion;
    if (!has_group && p[2] != kVersionNoGroup) return false;
    const std::size_t head = has_group ? kButtonHead : kButtonHeadV1;
    const std::size_t entry = has_group ? kButtonWire : kButtonWireV1;
    const std::size_t n = detail::get_u16_le(p + 4);
    if (n > MaxButtons) return false;
    if (len < kHeaderSize + n * entry) return false;

    Button loaded[MaxButtons];
    std::size_t off = kHeaderSize;
    for (std::size_t i = 0; i < n; ++i) {
      Button& e = loaded[i];
      e.entity_id = detail::get_u16_le(p + off);
      e.seen = detail::get_u16_le(p + off + 2);
      e.bound_to = detail::get_u16_le(p + off + 4);
      e.bound_group = has_group ? p[off + 6] : static_cast<std::uint8_t>(0);
      // Either both halves of a group binding are there or neither is: half of one would make
      // a key switch a group nobody named, or none at all while the app says it does.
      if ((e.bound_to == kGroupTarget) != (e.bound_group != 0)) return false;
      if (e.entity_id == 0) return false;
      for (std::size_t k = 0; k < i; ++k) {
        if (loaded[k].entity_id == e.entity_id) return false;
      }
      off += head;
      for (std::size_t g = 0; g < kGestures; ++g, off += kBindingWire) {
        const std::uint8_t* r = p + off;
        if (r[0] > kOpMax) return false;
        Binding& b = e.gestures[g];
        b.op = static_cast<Op>(r[0]);
        b.entity = detail::get_u16_le(r + 1);
        b.attr = r[3];
        if (b.op == Op::Set) {
          const auto vt = static_cast<hubproto::ValueType>(r[4]);
          if (hubproto::value_size(vt) == 0 || r[5] != hubproto::value_size(vt)) return false;
          b.value.type = vt;
          b.value.len = r[5];
          std::memcpy(b.value.raw, r + 6, 4);
        }
      }
      e.active = true;
    }
    clear_all();
    for (std::size_t i = 0; i < n; ++i) items_[i] = loaded[i];
    return true;
  }

 private:
  // Field by field, not `b = Button{}`: assigning a fresh aggregate that holds an array of
  // bindings makes the xtensa GCC of ESP-IDF 5.5 die with an internal compiler error
  // (gimple_add_tmp_var, gimplify.cc:774). The behaviour is identical.
  static void reset(Button& b) noexcept {
    b.active = false;
    b.entity_id = 0;
    b.seen = 0;
    b.bound_to = 0;
    b.bound_group = 0;
    for (std::size_t g = 0; g < kGestures; ++g) {
      b.gestures[g].op = Op::None;
      b.gestures[g].entity = 0;
      b.gestures[g].attr = 0;
      b.gestures[g].value = hubproto::Value{};
    }
  }

  static std::uint16_t gesture_bit(Gesture g) noexcept {
    return static_cast<std::uint16_t>(1u << static_cast<std::uint8_t>(g));
  }

  static bool any_action(const Button& e) noexcept {
    for (const Binding& b : e.gestures) {
      if (b.op != Op::None) return true;
    }
    return false;
  }

  Button* find_mut(std::uint16_t button) noexcept {
    for (Button& e : items_) {
      if (e.active && e.entity_id == button) return &e;
    }
    return nullptr;
  }

  /** The button's record, creating it if this is the first thing we know about it. */
  Button* slot_for(std::uint16_t button) noexcept {
    Button* e = find_mut(button);
    if (e != nullptr) return e;
    for (Button& f : items_) {
      if (!f.active) {
        reset(f);
        f.active = true;
        f.entity_id = button;
        return &f;
      }
    }
    return nullptr;
  }

  Button items_[MaxButtons] = {};
};

}  // namespace core
