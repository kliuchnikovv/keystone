#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstring>

#include "core/command_dispatcher.hpp"
#include "core/entity_registry.hpp"
#include "core/in_memory_link.hpp"
#include "core/rule_engine.hpp"
#include "core/state_machine.hpp"
#include "core/uart_transport.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"
#include "hubproto/version.hpp"

using core::EntityRegistry;
using core::InMemoryLink;
using core::Rule;
using core::UartTransport;
using hubproto::AttrDecl;
using hubproto::CmdAckStatus;
using hubproto::DeviceType;
using hubproto::Header;
using hubproto::MsgType;
using hubproto::StateEntry;
using hubproto::Value;
using hubproto::ValueType;

namespace {

using Registry = EntityRegistry<>;
using Dispatcher = core::CommandDispatcher<Registry>;
using Rules = core::RuleEngine<Dispatcher>;

void declare_one(Registry& reg, std::uint8_t chip_id, std::uint16_t entity_id,
                 DeviceType dt, std::uint8_t attr_id, ValueType vt) {
  const std::array<AttrDecl, 1> attrs{{{attr_id, vt, 0x07}}};
  std::array<std::uint8_t, 32> buf{};
  auto r = hubproto::encode_declare(entity_id, dt, attrs.data(), 1, nullptr, buf.data(),
                                    buf.size());
  REQUIRE(r.ok);
  hubproto::DeclareView v{};
  REQUIRE(hubproto::decode_declare(buf.data(), r.len, v));
  REQUIRE(reg.declare(chip_id, v));
}

void publish_state(UartTransport& chip, std::uint16_t entity_id,
                   std::uint8_t attr_id, const Value& v) {
  const std::array<StateEntry, 1> e{{{attr_id, v}}};
  std::array<std::uint8_t, 32> buf{};
  auto r = hubproto::encode_state(entity_id, e.data(), 1, buf.data(), buf.size());
  REQUIRE(r.ok);
  Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = MsgType::State;
  h.chip_id = 0x01;
  h.entity_id = entity_id;
  chip.publish(h, buf.data(), r.len);
}

// The chip: records COMMANDs (decoded as bool) and acks them.
struct LightChip {
  UartTransport* bus = nullptr;
  int commands = 0;
  Header last{};
  Value last_value{};
  static void on(void* ctx, const Header& h, const std::uint8_t* p, std::size_t n) {
    if (h.type != MsgType::Command) return;
    auto* c = static_cast<LightChip*>(ctx);
    hubproto::Command cmd{};
    REQUIRE(hubproto::decode_command(p, n, ValueType::Bool, cmd));
    ++c->commands;
    c->last = h;
    c->last_value = cmd.value;
    std::uint8_t buf[1];
    hubproto::encode_cmd_ack(CmdAckStatus::Ok, buf, sizeof(buf));
    Header ack{};
    ack.version = hubproto::kProtocolVersion;
    ack.type = MsgType::CmdAck;
    ack.chip_id = h.chip_id;
    ack.seq = h.seq;
    ack.entity_id = h.entity_id;
    c->bus->publish(ack, buf, 1);
  }
};

struct Clock {
  std::uint32_t t = 0;
  static std::uint32_t now(void* ctx) { return static_cast<Clock*>(ctx)->t; }
};

bool truthy(const Value& v) { return v.as_bool(); }

}  // namespace

TEST_CASE("occupancy STATE fires a rule that commands the light on (end to end)") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);

  Registry reg;
  declare_one(reg, 0x01, 0x0010, DeviceType::Occupancy, 0x50, ValueType::Bool);
  declare_one(reg, 0x01, 0x0020, DeviceType::Light, 0x01, ValueType::Bool);

  core::StateMachine<Registry> sm(brain, reg);
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules rules(disp, &Clock::now, &clock);

  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.match = &truthy;
  r.actions.first().entity = 0x0020;
  r.actions.first().attr = 0x01;
  r.actions.first().value = Value::make_bool(true);
  REQUIRE(rules.add_rule(r));

  REQUIRE(sm.on_change(&Rules::on_state_change, &rules));

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  // Motion detected.
  publish_state(chip, 0x0010, 0x50, Value::make_bool(true));

  REQUIRE(light.commands == 1);
  CHECK(light.last.entity_id == 0x0020);
  CHECK(light.last.chip_id == 0x01);
  CHECK(light.last_value.as_bool() == true);
  CHECK(disp.pending_count() == 0);  // the chip acked
}

TEST_CASE("a rule does not fire when its predicate is false") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  declare_one(reg, 0x01, 0x0010, DeviceType::Occupancy, 0x50, ValueType::Bool);
  declare_one(reg, 0x01, 0x0020, DeviceType::Light, 0x01, ValueType::Bool);

  core::StateMachine<Registry> sm(brain, reg);
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules rules(disp, &Clock::now, &clock);
  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.match = &truthy;
  r.actions.first().entity = 0x0020;
  r.actions.first().attr = 0x01;
  r.actions.first().value = Value::make_bool(true);
  rules.add_rule(r);
  sm.on_change(&Rules::on_state_change, &rules);

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  publish_state(chip, 0x0010, 0x50, Value::make_bool(false));  // no motion
  CHECK(light.commands == 0);
}

TEST_CASE("a change to an unrelated attribute does not fire the rule") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  declare_one(reg, 0x01, 0x0010, DeviceType::Occupancy, 0x50, ValueType::Bool);
  declare_one(reg, 0x01, 0x0030, DeviceType::Contact, 0x51, ValueType::Bool);
  declare_one(reg, 0x01, 0x0020, DeviceType::Light, 0x01, ValueType::Bool);

  core::StateMachine<Registry> sm(brain, reg);
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules rules(disp, &Clock::now, &clock);
  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.match = &truthy;
  r.actions.first().entity = 0x0020;
  r.actions.first().attr = 0x01;
  r.actions.first().value = Value::make_bool(true);
  rules.add_rule(r);
  sm.on_change(&Rules::on_state_change, &rules);

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  publish_state(chip, 0x0030, 0x51, Value::make_bool(true));  // contact, not occupancy
  CHECK(light.commands == 0);
}

TEST_CASE("a null predicate matches any change") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  declare_one(reg, 0x01, 0x0010, DeviceType::Occupancy, 0x50, ValueType::Bool);
  declare_one(reg, 0x01, 0x0020, DeviceType::Light, 0x01, ValueType::Bool);

  core::StateMachine<Registry> sm(brain, reg);
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules rules(disp, &Clock::now, &clock);
  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.match = nullptr;  // always
  r.actions.first().entity = 0x0020;
  r.actions.first().attr = 0x01;
  r.actions.first().value = Value::make_bool(false);
  rules.add_rule(r);
  sm.on_change(&Rules::on_state_change, &rules);

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  publish_state(chip, 0x0010, 0x50, Value::make_bool(false));
  CHECK(light.commands == 1);
}

TEST_CASE("add_rule reports when the table is full") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  Registry reg;
  Dispatcher disp(brain, reg);
  Clock clock;
  core::RuleEngine<Dispatcher, 1> rules(disp, &Clock::now, &clock);

  Rule r{};
  CHECK(rules.add_rule(r));
  CHECK_FALSE(rules.add_rule(r));
  CHECK(rules.rule_count() == 1);
}

// ---- data-driven rules: comparison + persistence ---------------------------

TEST_CASE("value_matches compares numerically per type") {
  using core::CmpOp;
  CHECK(core::value_matches(Value::make_u16(5), CmpOp::Always, Value::make_u16(0)));
  CHECK(core::value_matches(Value::make_u16(5), CmpOp::Gt, Value::make_u16(3)));
  CHECK_FALSE(core::value_matches(Value::make_u16(3), CmpOp::Gt, Value::make_u16(3)));
  CHECK(core::value_matches(Value::make_u16(3), CmpOp::Ge, Value::make_u16(3)));
  CHECK(core::value_matches(Value::make_i16(-5), CmpOp::Lt, Value::make_i16(2)));
  CHECK(core::value_matches(Value::make_u32(4000000000u), CmpOp::Gt, Value::make_u32(1)));
  CHECK(core::value_matches(Value::make_f32(1.5f), CmpOp::Le, Value::make_f32(1.5f)));
  CHECK(core::value_matches(Value::make_bool(true), CmpOp::Eq, Value::make_bool(true)));
  CHECK(core::value_matches(Value::make_bool(true), CmpOp::Ne, Value::make_bool(false)));
  CHECK(core::value_matches(Value::make_xy(1, 2), CmpOp::Eq, Value::make_xy(1, 2)));
  CHECK_FALSE(core::value_matches(Value::make_xy(1, 2), CmpOp::Lt, Value::make_xy(3, 4)));
  // Type mismatch never matches.
  CHECK_FALSE(core::value_matches(Value::make_u16(1), CmpOp::Eq, Value::make_u8(1)));
}

TEST_CASE("a data rule (op + operand) fires through the engine and can be removed") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);

  Registry reg;
  declare_one(reg, 0x01, 0x0010, DeviceType::Sensor, 0x13, ValueType::U16);
  declare_one(reg, 0x01, 0x0020, DeviceType::Light, 0x01, ValueType::Bool);

  core::StateMachine<Registry> sm(brain, reg);
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules rules(disp, &Clock::now, &clock);

  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x13;
  r.match = nullptr;
  r.op = core::CmpOp::Gt;
  r.operand = Value::make_u16(100);
  r.actions.first().entity = 0x0020;
  r.actions.first().attr = 0x01;
  r.actions.first().value = Value::make_bool(true);
  REQUIRE(rules.add_rule(r));
  REQUIRE(sm.on_change(&Rules::on_state_change, &rules));

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  publish_state(chip, 0x0010, 0x13, Value::make_u16(50));
  CHECK(light.commands == 0);
  publish_state(chip, 0x0010, 0x13, Value::make_u16(150));
  CHECK(light.commands == 1);

  REQUIRE(rules.remove_rule(0));
  CHECK(rules.rule_count() == 0);
  CHECK_FALSE(rules.remove_rule(0));
  publish_state(chip, 0x0010, 0x13, Value::make_u16(200));
  CHECK(light.commands == 1);
}

TEST_CASE("data rules round-trip through save/load; in-code rules are kept and not stored") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  Registry reg;
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules a(disp, &Clock::now, &clock);

  Rule code_rule{};
  code_rule.match = &truthy;  // in-code: not persisted
  REQUIRE(a.add_rule(code_rule));
  Rule d1{};
  d1.trigger_entity = 0x0102; d1.trigger_attr = 0x13; d1.match = nullptr;
  d1.op = core::CmpOp::Ge; d1.operand = Value::make_u16(1500);
  d1.actions.first().entity = 0x0103; d1.actions.first().attr = 0x01; d1.actions.first().value = Value::make_bool(false);
  Rule d2 = d1;
  d2.op = core::CmpOp::Always; d2.operand = Value::make_bool(true);
  d2.actions.first().value = Value::make_bool(true);
  REQUIRE(a.add_rule(d1));
  REQUIRE(a.add_rule(d2));

  CHECK(a.stored_count() == 2);
  std::uint8_t buf[256];
  const std::size_t n = a.save(buf, sizeof(buf));
  REQUIRE(n == a.serialized_size());
  CHECK(a.save(buf, n - 1) == 0);

  Rules b(disp, &Clock::now, &clock);
  Rule b_code{};
  b_code.match = &truthy;
  REQUIRE(b.add_rule(b_code));
  Rule stale = d1;
  stale.trigger_entity = 0x0999;  // replaced by load
  REQUIRE(b.add_rule(stale));
  REQUIRE(b.load(buf, n));
  REQUIRE(b.rule_count() == 3);
  CHECK(b.rule_at(0)->match != nullptr);
  CHECK(b.rule_at(1)->trigger_entity == 0x0102);
  CHECK(b.rule_at(1)->op == core::CmpOp::Ge);
  CHECK(b.rule_at(1)->operand == Value::make_u16(1500));
  CHECK(b.rule_at(1)->actions.first().value == Value::make_bool(false));
  CHECK(b.rule_at(2)->actions.first().value == Value::make_bool(true));
}

TEST_CASE("load rejects corrupt buffers and leaves the rules untouched") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  Registry reg;
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules a(disp, &Clock::now, &clock);
  Rule d{};
  d.trigger_entity = 1; d.trigger_attr = 2; d.match = nullptr;
  d.op = core::CmpOp::Eq; d.operand = Value::make_u8(7);
  d.actions.first().entity = 3; d.actions.first().attr = 4; d.actions.first().value = Value::make_bool(true);
  REQUIRE(a.add_rule(d));

  std::uint8_t buf[128];
  const std::size_t n = a.save(buf, sizeof(buf));
  REQUIRE(n > 0);

  Rules b(disp, &Clock::now, &clock);
  CHECK_FALSE(b.load(buf, n - 1));          // truncated
  std::uint8_t bad[128];
  std::memcpy(bad, buf, n);
  bad[0] ^= 0xFF;
  CHECK_FALSE(b.load(bad, n));              // bad magic
  std::memcpy(bad, buf, n);
  bad[6 + 3] = 99;                          // unknown op
  CHECK_FALSE(b.load(bad, n));
  std::memcpy(bad, buf, n);
  bad[6 + 4] = 0x7F;                        // unknown value type
  CHECK_FALSE(b.load(bad, n));
  std::memcpy(bad, buf, n);
  bad[6 + 5] = 3;                           // length disagrees with type
  CHECK_FALSE(b.load(bad, n));
  CHECK(b.rule_count() == 0);
  CHECK(b.load(buf, n));
  CHECK(b.rule_count() == 1);
}

TEST_CASE("the fire hook is told which rule acts, before its action goes out") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  declare_one(reg, 0x01, 0x0010, DeviceType::Occupancy, 0x50, ValueType::Bool);
  declare_one(reg, 0x01, 0x0020, DeviceType::Light, 0x01, ValueType::Bool);

  core::StateMachine<Registry> sm(brain, reg);
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules rules(disp, &Clock::now, &clock);
  Rule never{};  // slot 0: another trigger, must stay silent
  never.trigger_entity = 0x0099;
  never.trigger_attr = 0x01;
  never.actions.first().entity = 0x0020;
  never.actions.first().attr = 0x01;
  never.actions.first().value = Value::make_bool(false);
  REQUIRE(rules.add_rule(never));
  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.match = &truthy;
  r.actions.first().entity = 0x0020;
  r.actions.first().attr = 0x01;
  r.actions.first().value = Value::make_bool(true);
  REQUIRE(rules.add_rule(r));
  sm.on_change(&Rules::on_state_change, &rules);

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  struct Seen {
    int fired = 0;
    std::size_t slot = 99;
    std::uint16_t target = 0;
    int commands_at_fire = -1;
    LightChip* light = nullptr;
  } seen;
  seen.light = &light;
  rules.set_fire_hook(
      [](void* ctx, std::size_t slot, const Rule& rule) {
        auto* s = static_cast<Seen*>(ctx);
        ++s->fired;
        s->slot = slot;
        s->target = rule.actions.first().entity;
        s->commands_at_fire = s->light->commands;
      },
      &seen);

  publish_state(chip, 0x0010, 0x50, Value::make_bool(false));  // predicate false: no fire
  CHECK(seen.fired == 0);
  publish_state(chip, 0x0010, 0x50, Value::make_bool(true));
  CHECK(seen.fired == 1);
  CHECK(seen.slot == 1);
  CHECK(seen.target == 0x0020);
  CHECK(seen.commands_at_fire == 0);  // told first
  CHECK(light.commands == 1);
}

// ---- action lists, names, ids and the switch (v3) --------------------------

namespace {

struct ListDisp {
  int sent = 0;
  bool send(std::uint16_t, std::uint8_t, const Value&, std::uint32_t,
            std::uint16_t& seq) {
    ++sent;
    seq = static_cast<std::uint16_t>(sent);
    return true;
  }
};

using ListRules = core::RuleEngine<ListDisp, 4>;

std::uint32_t list_now(void* c) { return *static_cast<std::uint32_t*>(c); }

Rule list_rule() {
  Rule r{};
  r.trigger_entity = 0x10;
  r.trigger_attr = 0x50;
  r.match = nullptr;
  r.op = core::CmpOp::Eq;
  r.operand = Value::make_bool(true);
  return r;
}

core::Action act(std::uint16_t entity, std::uint8_t attr, const Value& v,
                 std::uint32_t delay_s = 0) {
  core::Action a{};
  a.entity = entity;
  a.attr = attr;
  a.value = v;
  a.delay_s = delay_s;
  return a;
}

struct SeenActions {
  int calls = 0;
  core::ActionList list{};
  std::uint8_t id = 0;
};

void seen_actions(void* ctx, const Rule& rule, const core::ActionList& l,
                  std::uint32_t) {
  auto* s = static_cast<SeenActions*>(ctx);
  ++s->calls;
  s->list = l;
  s->id = rule.id;
}

void put_v2_value(std::uint8_t* p, const Value& v) {
  p[0] = static_cast<std::uint8_t>(v.type);
  p[1] = v.len;
  std::memcpy(p + 2, v.raw, 4);
}

}  // namespace

TEST_CASE("a rule fires its whole list of actions") {
  ListDisp disp;
  std::uint32_t now = 1000;
  ListRules eng(disp, &list_now, &now);
  SeenActions seen;
  eng.set_actions_hook(&seen_actions, &seen);

  Rule r = list_rule();
  r.id = 7;
  REQUIRE(r.actions.add(act(0x20, 0x01, Value::make_bool(false))));
  REQUIRE(r.actions.add(act(0x21, 0x01, Value::make_bool(false))));
  REQUIRE(r.actions.add(act(0x22, 0x01, Value::make_bool(true), 1800)));
  REQUIRE(eng.add_rule(r));

  ListRules::on_state_change(&eng, 0x10, 0x50, Value::make_bool(true));

  CHECK(seen.calls == 1);
  CHECK(seen.id == 7);
  REQUIRE(seen.list.count == 3);
  CHECK(seen.list.items[0].entity == 0x20);
  CHECK(seen.list.items[1].entity == 0x21);
  CHECK(seen.list.items[2].entity == 0x22);
  CHECK(seen.list.items[2].delay_s == 1800);
}

TEST_CASE("a disabled rule does not fire") {
  ListDisp disp;
  std::uint32_t now = 1000;
  ListRules eng(disp, &list_now, &now);
  SeenActions seen;
  eng.set_actions_hook(&seen_actions, &seen);

  Rule r = list_rule();
  r.id = 3;
  r.enabled = false;
  REQUIRE(r.actions.add(act(0x20, 0x01, Value::make_bool(true))));
  REQUIRE(eng.add_rule(r));

  ListRules::on_state_change(&eng, 0x10, 0x50, Value::make_bool(true));

  CHECK(seen.calls == 0);
  CHECK(disp.sent == 0);
}

TEST_CASE("a v2 blob loads: one action, no delay, enabled, with a fresh id") {
  std::uint8_t blob[6 + 36] = {};
  core::detail::put_u16_le(blob, ListRules::kMagic);
  blob[2] = 2;  // version
  blob[3] = 0;
  core::detail::put_u16_le(blob + 4, 1);
  std::uint8_t* e = blob + 6;
  core::detail::put_u16_le(e, 0x0102);
  e[2] = 0x13;
  e[3] = static_cast<std::uint8_t>(core::CmpOp::Ge);
  put_v2_value(e + 4, Value::make_u16(1500));
  core::detail::put_u16_le(e + 10, 0x0103);
  e[12] = 0x01;
  put_v2_value(e + 13, Value::make_bool(false));
  core::detail::put_u16_le(e + 19, core::kNoWindow);
  core::detail::put_u16_le(e + 21, 0);
  core::detail::put_u16_le(e + 23, 0);
  e[25] = 0;

  ListDisp disp;
  std::uint32_t now = 0;
  ListRules eng(disp, &list_now, &now);
  REQUIRE(eng.load(blob, sizeof(blob)));
  const Rule* r = eng.rule_at(0);
  REQUIRE(r != nullptr);
  REQUIRE(r->actions.count == 1);
  CHECK(r->actions.items[0].entity == 0x0103);
  CHECK(r->actions.items[0].attr == 0x01);
  CHECK(r->actions.items[0].value == Value::make_bool(false));
  CHECK(r->actions.items[0].delay_s == 0);
  CHECK(r->enabled);
  CHECK(r->id != 0);
  CHECK(r->name[0] == '\0');
}

TEST_CASE("a v3 blob survives a round trip with two actions and a name") {
  ListDisp disp;
  std::uint32_t now = 0;
  ListRules a(disp, &list_now, &now);
  Rule r = list_rule();
  r.id = 12;
  r.enabled = false;
  std::strcpy(r.name, "Evening");
  REQUIRE(r.actions.add(act(0x20, 0x01, Value::make_bool(true))));
  REQUIRE(r.actions.add(act(0x21, 0x02, Value::make_u8(40), 600)));
  REQUIRE(a.add_rule(r));

  std::uint8_t buf[512];
  const std::size_t n = a.save(buf, sizeof(buf));
  REQUIRE(n == a.serialized_size());

  ListRules b(disp, &list_now, &now);
  REQUIRE(b.load(buf, n));
  const Rule* got = b.rule_at(0);
  REQUIRE(got != nullptr);
  CHECK(got->id == 12);
  CHECK_FALSE(got->enabled);
  CHECK(std::strcmp(got->name, "Evening") == 0);
  REQUIRE(got->actions.count == 2);
  CHECK(got->actions.items[0].entity == 0x20);
  CHECK(got->actions.items[0].delay_s == 0);
  CHECK(got->actions.items[1].entity == 0x21);
  CHECK(got->actions.items[1].value == Value::make_u8(40));
  CHECK(got->actions.items[1].delay_s == 600);
}

TEST_CASE("entries are variable length: a one-action rule is shorter than an eight-action one") {
  ListDisp disp;
  std::uint32_t now = 0;
  ListRules small(disp, &list_now, &now);
  Rule one = list_rule();
  one.id = 1;
  REQUIRE(one.actions.add(act(0x20, 0x01, Value::make_bool(true))));
  REQUIRE(small.add_rule(one));

  ListRules big(disp, &list_now, &now);
  Rule many = list_rule();
  many.id = 2;
  for (std::size_t i = 0; i < core::kMaxActions; ++i) {
    REQUIRE(many.actions.add(act(static_cast<std::uint16_t>(0x20 + i), 0x01,
                                 Value::make_bool(true))));
  }
  REQUIRE(big.add_rule(many));

  CHECK(small.serialized_size() < big.serialized_size());
  CHECK(big.serialized_size() - small.serialized_size() ==
        (core::kMaxActions - 1) * core::kActionWireSize);
}

TEST_CASE("replace_by_id keeps the cool-down bookkeeping of the slot") {
  ListDisp disp;
  std::uint32_t now = 1000;
  ListRules eng(disp, &list_now, &now);
  SeenActions seen;
  eng.set_actions_hook(&seen_actions, &seen);

  Rule r = list_rule();
  r.id = 5;
  r.cooldown_s = 60;
  REQUIRE(r.actions.add(act(0x20, 0x01, Value::make_bool(true))));
  REQUIRE(eng.add_rule(r));

  ListRules::on_state_change(&eng, 0x10, 0x50, Value::make_bool(true));
  CHECK(seen.calls == 1);

  Rule edited = r;
  edited.actions = core::ActionList{};
  REQUIRE(edited.actions.add(act(0x21, 0x01, Value::make_bool(false))));
  REQUIRE(eng.replace_by_id(5, edited));
  REQUIRE(eng.find_by_id(5) != nullptr);
  CHECK(eng.find_by_id(5)->actions.items[0].entity == 0x21);

  now = 1000 + 30 * 1000;  // still inside the cool-down
  ListRules::on_state_change(&eng, 0x10, 0x50, Value::make_bool(true));
  CHECK(seen.calls == 1);

  now = 1000 + 61 * 1000;
  ListRules::on_state_change(&eng, 0x10, 0x50, Value::make_bool(true));
  CHECK(seen.calls == 2);
}
