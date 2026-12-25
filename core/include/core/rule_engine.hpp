// RuleEngine: a minimal in-code trigger -> condition -> action table (SPEC §7).
//
// Because every entity from every radio chip converges on one brain, cross-device
// rules ("occupancy in hall -> light in kitchen") run locally with no radio
// races. A rule fires when a state change matches its trigger entity/attr and its
// predicate; the action sends a COMMAND via the CommandDispatcher.
//
// Wire the engine to StateMachine::on_change via on_state_change. Time for the
// dispatched command comes from an injected NowFn (the core stays clock-free).
//
// Besides the trigger, a rule may carry optional constraints, all of which must
// hold for it to fire: a local time-of-day window, one extra state condition on
// another entity ("and plug.on_off == on"), and a cool-down. The clock and the
// state reader are injected (set_clock / set_state_reader); when a constraint
// needs one that is missing or unknown (clock not synced, state never reported)
// the rule does NOT fire.
// A later phase may swap this table for an embedded script (Berry/Lua).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/action_list.hpp"
#include "core/automation_id.hpp"
#include "core/endian.hpp"
#include "core/sun.hpp"
#include "hubproto/payload.hpp"

namespace core {

// Predicate on the changed value; nullptr means "always match".
using Predicate = bool (*)(const hubproto::Value& value);

// Data-driven comparison, so a rule can be stored, listed and edited at runtime
// (a Predicate function pointer can be none of those).
enum class CmpOp : std::uint8_t { Always = 0, Eq, Ne, Lt, Le, Gt, Ge };

// True if `v <op> operand`. Both must be the same type; XyColor supports only
// Eq/Ne (compared byte-wise). A type mismatch never matches.
inline bool value_matches(const hubproto::Value& v, CmpOp op,
                          const hubproto::Value& operand) noexcept {
  if (op == CmpOp::Always) return true;
  if (v.type != operand.type) return false;
  int cmp = 0;  // <0, 0, >0
  switch (v.type) {
    case hubproto::ValueType::Bool:
    case hubproto::ValueType::U8:
    case hubproto::ValueType::Enum8: {
      const int a = v.raw[0], b = operand.raw[0];
      cmp = (a > b) - (a < b);
      break;
    }
    case hubproto::ValueType::I16: {
      const int a = v.as_i16(), b = operand.as_i16();
      cmp = (a > b) - (a < b);
      break;
    }
    case hubproto::ValueType::U16: {
      const int a = v.as_u16(), b = operand.as_u16();
      cmp = (a > b) - (a < b);
      break;
    }
    case hubproto::ValueType::U32: {
      const std::uint32_t a = v.as_u32(), b = operand.as_u32();
      cmp = (a > b) - (a < b);
      break;
    }
    case hubproto::ValueType::F32: {
      const float a = v.as_f32(), b = operand.as_f32();
      cmp = (a > b) - (a < b);
      break;
    }
    case hubproto::ValueType::XyColor:
      if (op != CmpOp::Eq && op != CmpOp::Ne) return false;
      cmp = std::memcmp(v.raw, operand.raw, 4) == 0 ? 0 : 1;
      break;
    default:
      return false;
  }
  switch (op) {
    case CmpOp::Eq: return cmp == 0;
    case CmpOp::Ne: return cmp != 0;
    case CmpOp::Lt: return cmp < 0;
    case CmpOp::Le: return cmp <= 0;
    case CmpOp::Gt: return cmp > 0;
    case CmpOp::Ge: return cmp >= 0;
    case CmpOp::Always: return true;
  }
  return false;
}

// A rule matches when `match` (if set) accepts the value, otherwise when
// `value <op> operand` holds. Only rules without a `match` function are stored.
inline constexpr std::uint16_t kNoWindow = 0xFFFF;  // Rule::window_start: no time window

struct Rule {
  // Identity. The app addresses an automation by id and shows it by name, so a
  // rule deleted beside this one cannot turn this one into something else.
  std::uint8_t    id = 0;          // handed out by IdSpace; 0 = not numbered yet
  char            name[kAutomationNameCap] = {};  // "" = the app words it itself
  bool            enabled = true;  // switched off: the rule stays quiet

  std::uint16_t   trigger_entity;
  std::uint8_t    trigger_attr;
  Predicate       match;
  ActionList      actions{};       // every step, each with its own delay
  CmpOp           op = CmpOp::Always;
  hubproto::Value operand{};

  // Optional constraints (defaults = none). Persisted with the rule.
  // Local time-of-day window [start, end); start > end wraps midnight (22:00-06:00).
  // Each end is a time point (core/sun.hpp): a fixed minute, or relative to sunrise/sunset
  // ("sunset+30"). start == kNoWindow disables the window; equal ends are invalid.
  std::uint16_t   window_start = kNoWindow;
  std::uint16_t   window_end = 0;
  std::uint16_t   cooldown_s = 0;  // min seconds between firings (0 = none)
  // One extra condition on the CURRENT value of another attribute.
  bool            has_cond = false;
  std::uint16_t   cond_entity = 0;
  std::uint8_t    cond_attr = 0;
  CmpOp           cond_op = CmpOp::Always;
  hubproto::Value cond_operand{};
};

template <typename Dispatcher, std::size_t MaxRules = 16>
class RuleEngine {
 public:
  using NowFn = std::uint32_t (*)(void* ctx);
  // Local minute of day 0..1439, or -1 while the wall clock is unknown.
  using MinuteFn = int (*)(void* ctx);
  // Current value of an attribute; false if it was never reported.
  using ReadFn = bool (*)(void* ctx, std::uint16_t entity, std::uint8_t attr,
                          hubproto::Value& out);

  // Handed the whole list when a rule fires, instead of the engine sending one
  // command. The brain queues it for the main loop: a delayed action, a scene
  // and a group are none of them "a command to one entity", and rules are
  // evaluated on the UART task, which must not touch the registry. Without a
  // hook the engine falls back to dispatching the actions that have no delay.
  // Called from whatever context evaluates the rules: keep it quick and
  // thread-safe.
  using ActionsFn = void (*)(void* ctx, const Rule& rule, const ActionList& actions,
                             std::uint32_t now);

  RuleEngine(Dispatcher& dispatcher, NowFn now_fn, void* now_ctx) noexcept
      : disp_(dispatcher), now_fn_(now_fn), now_ctx_(now_ctx) {}

  // Today's sunrise/sunset in local minutes; false while the location or the date is unknown.
  using SunFn = bool (*)(void* ctx, SunTimes& out);

  void set_clock(MinuteFn fn, void* ctx) noexcept { clock_fn_ = fn; clock_ctx_ = ctx; }
  void set_sun(SunFn fn, void* ctx) noexcept { sun_fn_ = fn; sun_ctx_ = ctx; }
  void set_actions_hook(ActionsFn fn, void* ctx) noexcept { actions_fn_ = fn; actions_ctx_ = ctx; }

  // Told that rule `slot` is about to act (every constraint passed, cool-down over), before its
  // action is dispatched. For the event history; same context rules are evaluated in.
  using FireFn = void (*)(void* ctx, std::size_t slot, const Rule& rule);
  void set_fire_hook(FireFn fn, void* ctx) noexcept { fire_fn_ = fn; fire_ctx_ = ctx; }
  void set_state_reader(ReadFn fn, void* ctx) noexcept { read_fn_ = fn; read_ctx_ = ctx; }

  // Is `minute` inside the rule's time window? No window = always; window set but
  // minute unknown (-1) = never. A sun-relative end needs `sun`; without it (no location, polar
  // day/night) the answer is "never", like an unknown clock. A sun-relative end that lands outside
  // the day wraps (sunset+300 is 01:xx).
  static bool in_window(const Rule& r, int minute, const SunTimes* sun = nullptr) noexcept {
    if (r.window_start == kNoWindow) return true;
    if (minute < 0) return false;
    int s = 0, e = 0;
    if (!point_minute(r.window_start, sun, s) || !point_minute(r.window_end, sun, e)) return false;
    s = ((s % 1440) + 1440) % 1440;
    e = ((e % 1440) + 1440) % 1440;
    if (s == e) return false;
    return s < e ? (minute >= s && minute < e) : (minute >= s || minute < e);
  }

  // Add a rule. Returns false if the table is full.
  bool add_rule(const Rule& rule) noexcept;

  // Adapter matching StateMachine::ChangeFn — register with sm.on_change().
  static void on_state_change(void* ctx, std::uint16_t entity_id,
                              std::uint8_t attr_id,
                              const hubproto::Value& value) noexcept {
    static_cast<RuleEngine*>(ctx)->evaluate(entity_id, attr_id, value);
  }

  std::size_t rule_count() const noexcept { return static_cast<std::size_t>(count_); }
  static constexpr std::size_t capacity() noexcept { return MaxRules; }

  // Rule at index i, or nullptr.
  const Rule* rule_at(std::size_t i) const noexcept {
    return i < static_cast<std::size_t>(count_) ? &rules_[i] : nullptr;
  }

  // Remove rule i (later rules shift down). Returns false if out of range.
  bool remove_rule(std::size_t i) noexcept {
    if (i >= static_cast<std::size_t>(count_)) return false;
    for (int j = static_cast<int>(i); j + 1 < count_; ++j) {
      rules_[j] = rules_[j + 1];
      fired_[j] = fired_[j + 1];
      last_fire_ms_[j] = last_fire_ms_[j + 1];
    }
    --count_;
    return true;
  }

  // Rule with this id, or nullptr. Id 0 means "not numbered" and matches nothing.
  const Rule* find_by_id(std::uint8_t id) const noexcept {
    if (id == 0) return nullptr;
    for (int i = 0; i < count_; ++i) {
      if (rules_[i].id == id) return &rules_[i];
    }
    return nullptr;
  }

  // Edit in place, keeping the slot's cool-down bookkeeping: editing a rule
  // must not hand it a fresh cool-down it never served.
  bool replace_by_id(std::uint8_t id, const Rule& r) noexcept {
    if (id == 0) return false;
    for (int i = 0; i < count_; ++i) {
      if (rules_[i].id != id) continue;
      rules_[i] = r;
      rules_[i].id = id;
      return true;
    }
    return false;
  }

  bool enable(std::uint8_t id, bool on) noexcept {
    if (id == 0) return false;
    for (int i = 0; i < count_; ++i) {
      if (rules_[i].id != id) continue;
      rules_[i].enabled = on;
      return true;
    }
    return false;
  }

  bool remove_by_id(std::uint8_t id) noexcept {
    if (id == 0) return false;
    for (int i = 0; i < count_; ++i) {
      if (rules_[i].id == id) return remove_rule(static_cast<std::size_t>(i));
    }
    return false;
  }

  // ---- persistence (data rules only: those without a `match` function) -----
  static constexpr std::uint16_t kMagic = 0x5255;  // 'UR'
  // v3 gives every rule an id, a name, a switch and a LIST of actions, which
  // makes its entries variable length. v1 (19-byte entries, no constraints) and
  // v2 (36-byte entries, one action) are still read: a firmware update that
  // silently dropped the person's automations would be worse than no update.
  static constexpr std::uint8_t  kVersion = 3;
  static constexpr std::size_t   kHeaderSize = 6;
  static constexpr std::size_t   kEntryWireSizeV1 = 19;
  static constexpr std::size_t   kEntryWireSizeV2 = 36;
  // Everything up to and including the action count; the actions follow it.
  static constexpr std::size_t   kEntryFixedV3 = 61;
  // The biggest a saved blob can be: every slot used, every slot holding a full
  // action list. A caller sizes its buffer from this — one too small makes save()
  // return 0, and a caller that reads that as "nothing to store" erases the key.
  static constexpr std::size_t   kMaxSerializedSize =
      kHeaderSize + MaxRules * (kEntryFixedV3 + kMaxActions * kActionWireSize);

  // The id counter travels in the blob header, so numbers are not reused after
  // a reboot either.
  std::uint8_t id_counter() const noexcept { return id_counter_; }
  void set_id_counter(std::uint8_t v) noexcept { id_counter_ = v; }

  std::size_t stored_count() const noexcept {
    std::size_t n = 0;
    for (int i = 0; i < count_; ++i) if (rules_[i].match == nullptr) ++n;
    return n;
  }

  static std::size_t entry_size(const Rule& r) noexcept {
    return kEntryFixedV3 + static_cast<std::size_t>(r.actions.count) * kActionWireSize;
  }

  std::size_t serialized_size() const noexcept {
    std::size_t n = kHeaderSize;
    for (int i = 0; i < count_; ++i) {
      if (rules_[i].match == nullptr) n += entry_size(rules_[i]);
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
    detail::put_u16_le(p + 4, static_cast<std::uint16_t>(stored_count()));
    std::size_t off = kHeaderSize;
    for (int i = 0; i < count_; ++i) {
      const Rule& r = rules_[i];
      if (r.match != nullptr) continue;
      detail::put_u16_le(p + off, r.trigger_entity);
      p[off + 2] = r.trigger_attr;
      p[off + 3] = static_cast<std::uint8_t>(r.op);
      put_value(p + off + 4, r.operand);
      detail::put_u16_le(p + off + 10, r.window_start);
      detail::put_u16_le(p + off + 12, r.window_end);
      detail::put_u16_le(p + off + 14, r.cooldown_s);
      p[off + 16] = r.has_cond ? 1 : 0;
      detail::put_u16_le(p + off + 17, r.cond_entity);
      p[off + 19] = r.cond_attr;
      p[off + 20] = static_cast<std::uint8_t>(r.cond_op);
      put_value(p + off + 21, r.cond_operand);
      p[off + 27] = r.id;
      p[off + 28] = r.enabled ? 1 : 0;
      std::memcpy(p + off + 29, r.name, kAutomationNameCap);
      p[off + 29 + kAutomationNameCap - 1] = 0;
      p[off + 60] = r.actions.count;
      for (std::uint8_t k = 0; k < r.actions.count; ++k) {
        put_action(p + off + kEntryFixedV3 + static_cast<std::size_t>(k) * kActionWireSize,
                   r.actions.items[k]);
      }
      off += entry_size(r);
    }
    return off;
  }

  // Replace the stored (data) rules with those in the buffer; in-code rules with
  // a `match` function are kept. All-or-nothing: a corrupt or oversized buffer
  // changes nothing and returns false.
  //
  // `ids`, when given, is the space shared with the other automation tables, so
  // a rule and a schedule can never end up with the same number. Without it the
  // table numbers its own migrated rules from its own counter, which is what a
  // test of this table alone sees.
  bool load(const void* in, std::size_t len, IdSpace* ids = nullptr) noexcept {
    if (in == nullptr || len < kHeaderSize) return false;
    const auto* p = static_cast<const std::uint8_t*>(in);
    const std::uint8_t ver = p[2];
    if (detail::get_u16_le(p) != kMagic || (ver != 1 && ver != 2 && ver != 3)) return false;
    const std::size_t n = detail::get_u16_le(p + 4);
    if (n > MaxRules) return false;
    std::size_t kept = 0;
    for (int i = 0; i < count_; ++i) if (rules_[i].match != nullptr) ++kept;
    if (kept + n > MaxRules) return false;

    std::uint8_t next = ids != nullptr ? ids->last() : id_counter_;
    if (ver == 3 && p[3] > next) next = p[3];

    // Two passes, no staging array: sixteen Rules is 3 KB of stack, and `load` runs
    // from the brain's 8 KB main task. The first pass parses every entry and throws it
    // away — it answers only "is the whole blob good?", which is what all-or-nothing
    // needs — and the second parses again, straight into the table.
    {
      Rule scratch;
      std::size_t probe_off = kHeaderSize;
      std::uint8_t probe_next = next;
      for (std::size_t i = 0; i < n; ++i) {
        if (!parse_entry(p, len, probe_off, ver, probe_next, scratch)) return false;
      }
    }

    int w = 0;
    for (int i = 0; i < count_; ++i) if (rules_[i].match != nullptr) rules_[w++] = rules_[i];
    std::size_t off = kHeaderSize;
    for (std::size_t i = 0; i < n; ++i) {
      // Cannot fail: the first pass read the same bytes with the same rules.
      if (!parse_entry(p, len, off, ver, next, rules_[w])) return false;
      ++w;
    }
    count_ = w;
    for (int i = 0; i < count_; ++i) fired_[i] = false;  // cool-downs restart
    id_counter_ = next;
    if (ids != nullptr) ids->observe(next);
    return true;
  }


 private:
  // One stored rule, from `p + off`, advancing `off` and raising `next` past any id it
  // carries. False means the blob is bad from here on.
  bool parse_entry(const std::uint8_t* p, std::size_t len, std::size_t& off, std::uint8_t ver,
                   std::uint8_t& next, Rule& r) const noexcept {
    r = Rule{};
    if (ver != 3) {
      const std::size_t esz = ver == 1 ? kEntryWireSizeV1 : kEntryWireSizeV2;
      if (len < off + esz) return false;
      const std::uint8_t* e = p + off;
      r.trigger_entity = detail::get_u16_le(e);
      r.trigger_attr = e[2];
      if (e[3] > static_cast<std::uint8_t>(CmpOp::Ge)) return false;
      r.op = static_cast<CmpOp>(e[3]);
      r.match = nullptr;
      if (!get_value(e + 4, r.operand)) return false;
      Action a{};
      a.entity = detail::get_u16_le(e + 10);
      a.attr = e[12];
      if (!get_value(e + 13, a.value)) return false;
      r.actions.add(a);
      if (ver == 2) {
        r.window_start = detail::get_u16_le(e + 19);
        r.window_end = detail::get_u16_le(e + 21);
        if (!window_ok(r)) return false;
        r.cooldown_s = detail::get_u16_le(e + 23);
        if (e[25] > 1) return false;
        r.has_cond = e[25] == 1;
        r.cond_entity = detail::get_u16_le(e + 26);
        r.cond_attr = e[28];
        if (e[29] > static_cast<std::uint8_t>(CmpOp::Ge)) return false;
        r.cond_op = static_cast<CmpOp>(e[29]);
        if (r.has_cond && !get_value(e + 30, r.cond_operand)) return false;
      }
      // Everything a v1/v2 rule does not carry: it is on, it has no name of
      // its own, and it gets the next free number.
      r.enabled = true;
      next = static_cast<std::uint8_t>(next + 1);
      if (next == 0) next = 1;
      r.id = next;
      off += esz;
      return true;
    }
    if (len < off + kEntryFixedV3) return false;
    const std::uint8_t* e = p + off;
    r.trigger_entity = detail::get_u16_le(e);
    r.trigger_attr = e[2];
    if (e[3] > static_cast<std::uint8_t>(CmpOp::Ge)) return false;
    r.op = static_cast<CmpOp>(e[3]);
    r.match = nullptr;
    if (!get_value(e + 4, r.operand)) return false;
    r.window_start = detail::get_u16_le(e + 10);
    r.window_end = detail::get_u16_le(e + 12);
    if (!window_ok(r)) return false;
    r.cooldown_s = detail::get_u16_le(e + 14);
    if (e[16] > 1) return false;
    r.has_cond = e[16] == 1;
    r.cond_entity = detail::get_u16_le(e + 17);
    r.cond_attr = e[19];
    if (e[20] > static_cast<std::uint8_t>(CmpOp::Ge)) return false;
    r.cond_op = static_cast<CmpOp>(e[20]);
    if (r.has_cond && !get_value(e + 21, r.cond_operand)) return false;
    r.id = e[27];
    if (e[28] > 1) return false;
    r.enabled = e[28] == 1;
    std::memcpy(r.name, e + 29, kAutomationNameCap);
    r.name[kAutomationNameCap - 1] = '\0';
    const std::uint8_t cnt = e[60];
    if (cnt > kMaxActions) return false;
    if (len < off + kEntryFixedV3 + static_cast<std::size_t>(cnt) * kActionWireSize) return false;
    for (std::uint8_t k = 0; k < cnt; ++k) {
      Action a{};
      if (!get_action(e + kEntryFixedV3 + static_cast<std::size_t>(k) * kActionWireSize, a)) return false;
      r.actions.add(a);
    }
    if (r.id > next) next = r.id;
    off += entry_size(r);
    return true;
  }

  // A window is either absent or two different, resolvable time points.
  static bool window_ok(const Rule& r) noexcept {
    if (r.window_start == kNoWindow) return true;
    return valid_point(r.window_start) && valid_point(r.window_end) &&
           r.window_start != r.window_end;
  }

  static void put_value(std::uint8_t* p, const hubproto::Value& v) noexcept {
    p[0] = static_cast<std::uint8_t>(v.type);
    p[1] = v.len;
    std::memcpy(p + 2, v.raw, 4);
  }
  // Rejects an unknown type or a length that disagrees with the type.
  static bool get_value(const std::uint8_t* p, hubproto::Value& v) noexcept {
    const auto t = static_cast<hubproto::ValueType>(p[0]);
    if (hubproto::value_size(t) == 0 || p[1] != hubproto::value_size(t)) return false;
    v.type = t;
    v.len = p[1];
    std::memcpy(v.raw, p + 2, 4);
    return true;
  }

  void evaluate(std::uint16_t entity_id, std::uint8_t attr_id,
                const hubproto::Value& value) noexcept;

  Dispatcher& disp_;
  NowFn now_fn_;
  void* now_ctx_;
  MinuteFn clock_fn_ = nullptr;
  void* clock_ctx_ = nullptr;
  ReadFn read_fn_ = nullptr;
  void* read_ctx_ = nullptr;
  SunFn sun_fn_ = nullptr;
  void* sun_ctx_ = nullptr;
  ActionsFn actions_fn_ = nullptr;
  void* actions_ctx_ = nullptr;
  FireFn fire_fn_ = nullptr;
  void* fire_ctx_ = nullptr;
  Rule rules_[MaxRules];
  bool fired_[MaxRules] = {};                // cool-down bookkeeping, not persisted
  std::uint32_t last_fire_ms_[MaxRules] = {};
  int count_ = 0;
  std::uint8_t id_counter_ = 0;
};

// ---- implementation -------------------------------------------------------

template <typename Dispatcher, std::size_t MaxRules>
bool RuleEngine<Dispatcher, MaxRules>::add_rule(const Rule& rule) noexcept {
  if (count_ >= static_cast<int>(MaxRules)) return false;
  fired_[count_] = false;
  rules_[count_++] = rule;
  return true;
}

template <typename Dispatcher, std::size_t MaxRules>
void RuleEngine<Dispatcher, MaxRules>::evaluate(
    std::uint16_t entity_id, std::uint8_t attr_id,
    const hubproto::Value& value) noexcept {
  for (int i = 0; i < count_; ++i) {
    const Rule& r = rules_[i];
    if (!r.enabled) continue;
    if (r.trigger_entity != entity_id || r.trigger_attr != attr_id) continue;
    if (r.match != nullptr) {
      if (!r.match(value)) continue;
    } else if (!value_matches(value, r.op, r.operand)) {
      continue;
    }

    // Optional constraints. Unknown clock / state = the rule stays quiet.
    if (r.window_start != kNoWindow) {
      const int minute = (clock_fn_ != nullptr) ? clock_fn_(clock_ctx_) : -1;
      SunTimes sun;
      const bool have_sun = sun_fn_ != nullptr && sun_fn_(sun_ctx_, sun);
      if (!in_window(r, minute, have_sun ? &sun : nullptr)) continue;
    }
    if (r.has_cond) {
      hubproto::Value cur{};
      if (read_fn_ == nullptr || !read_fn_(read_ctx_, r.cond_entity, r.cond_attr, cur) ||
          !value_matches(cur, r.cond_op, r.cond_operand)) {
        continue;
      }
    }

    const std::uint32_t now = (now_fn_ != nullptr) ? now_fn_(now_ctx_) : 0;
    if (r.cooldown_s != 0 && now_fn_ != nullptr && fired_[i] &&
        static_cast<std::uint32_t>(now - last_fire_ms_[i]) <
            static_cast<std::uint32_t>(r.cooldown_s) * 1000u) {
      continue;
    }
    if (fire_fn_ != nullptr) fire_fn_(fire_ctx_, static_cast<std::size_t>(i), r);
    if (actions_fn_ != nullptr) {
      actions_fn_(actions_ctx_, r, r.actions, now);
    } else {
      // No hook: the engine can still do the immediate part on its own.
      for (std::uint8_t k = 0; k < r.actions.count; ++k) {
        const Action& a = r.actions.items[k];
        if (a.delay_s != 0) continue;
        std::uint16_t seq = 0;
        disp_.send(a.entity, a.attr, a.value, now, seq);
      }
    }
    fired_[i] = true;
    last_fire_ms_[i] = now;
  }
}

}  // namespace core
