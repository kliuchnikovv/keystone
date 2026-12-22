#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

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
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(true);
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
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(true);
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
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(true);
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
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(false);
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
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(true);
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
  d1.action_entity = 0x0103; d1.action_attr = 0x01; d1.action_value = Value::make_bool(false);
  Rule d2 = d1;
  d2.op = core::CmpOp::Always; d2.operand = Value::make_bool(true);
  d2.action_value = Value::make_bool(true);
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
  CHECK(b.rule_at(1)->action_value == Value::make_bool(false));
  CHECK(b.rule_at(2)->action_value == Value::make_bool(true));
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
  d.action_entity = 3; d.action_attr = 4; d.action_value = Value::make_bool(true);
  REQUIRE(a.add_rule(d));

  std::uint8_t buf[64];
  const std::size_t n = a.save(buf, sizeof(buf));
  REQUIRE(n > 0);

  Rules b(disp, &Clock::now, &clock);
  CHECK_FALSE(b.load(buf, n - 1));          // truncated
  std::uint8_t bad[64];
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
  never.action_entity = 0x0020;
  never.action_attr = 0x01;
  never.action_value = Value::make_bool(false);
  REQUIRE(rules.add_rule(never));
  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.match = &truthy;
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(true);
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
        s->target = rule.action_entity;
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

namespace {
// A LastSeen table shared between the rule engine (as reader) and the test
// (as writer). The brain's main loop plays the writer role in real life.
struct SeenCtx {
  std::uint32_t age_for(std::uint16_t entity, std::uint32_t now_s) const {
    for (const auto& r : rows)
      if (r.first == entity) return now_s >= r.second ? now_s - r.second : 0u;
    return UINT32_MAX;
  }
  void observe(std::uint16_t entity, std::uint32_t now_s) {
    for (auto& r : rows) if (r.first == entity) { r.second = now_s; return; }
    rows.push_back({entity, now_s});
  }
  std::vector<std::pair<std::uint16_t, std::uint32_t>> rows;
  std::uint32_t now_s = 0;
};
}  // namespace

TEST_CASE("CmpOp::LastSeenGt fires once when the sensor goes quiet, re-arms when it comes back") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  declare_one(reg, 0x01, 0x0010, DeviceType::Occupancy, 0x50, ValueType::Bool);
  declare_one(reg, 0x01, 0x0020, DeviceType::Light, 0x01, ValueType::Bool);

  Dispatcher disp(brain, reg);
  Clock clock;  // milliseconds; LastSeen uses seconds
  Rules rules(disp, &Clock::now, &clock);

  SeenCtx seen;
  rules.set_last_seen_reader(
      [](void* ctx, std::uint16_t entity) {
        auto* s = static_cast<SeenCtx*>(ctx);
        return s->age_for(entity, s->now_s);
      },
      &seen);

  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.op = core::CmpOp::LastSeenGt;
  r.operand = Value::make_u32(600);  // 10 minutes
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(false);  // light off
  REQUIRE(rules.add_rule(r));

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  // Never seen -> stale, but for a sensor the brain has not learned yet we
  // still fire (that is the real "quiet room since boot" case).
  seen.now_s = 100;
  rules.tick(seen.now_s);
  CHECK(light.commands == 1);  // fired on first tick that saw it stale

  // A second tick later, still quiet: must NOT fire again.
  seen.now_s = 200;
  rules.tick(seen.now_s);
  CHECK(light.commands == 1);

  // Sensor comes back -> the rule re-arms silently.
  seen.observe(0x0010, 300);
  seen.now_s = 300;
  rules.tick(seen.now_s);
  CHECK(light.commands == 1);  // re-arm is quiet

  // Still within 10 minutes of the last activity: quiet.
  seen.now_s = 300 + 599;
  rules.tick(seen.now_s);
  CHECK(light.commands == 1);

  // Now past 10 minutes since the last activity -> fire once more.
  seen.now_s = 300 + 601;
  rules.tick(seen.now_s);
  CHECK(light.commands == 2);

  // Still stale a minute later: must stay quiet.
  seen.now_s = 300 + 661;
  rules.tick(seen.now_s);
  CHECK(light.commands == 2);
}

TEST_CASE("a LastSeenGt rule is NOT evaluated on state changes") {
  // A sensor that keeps reporting would otherwise trip the rule every time it
  // sends a STATE — the whole point of this trigger is that it waits for
  // silence. evaluate() must ignore LastSeenGt.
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
  SeenCtx seen;
  rules.set_last_seen_reader(
      [](void* ctx, std::uint16_t entity) {
        return static_cast<SeenCtx*>(ctx)->age_for(entity, static_cast<SeenCtx*>(ctx)->now_s);
      },
      &seen);

  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.op = core::CmpOp::LastSeenGt;
  r.operand = Value::make_u32(600);
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(false);
  REQUIRE(rules.add_rule(r));
  sm.on_change(&Rules::on_state_change, &rules);

  LightChip light{&chip};
  chip.subscribe(&LightChip::on, &light);

  // A STATE arrives but tick() has not run: the LastSeenGt rule must stay quiet.
  publish_state(chip, 0x0010, 0x50, Value::make_bool(true));
  CHECK(light.commands == 0);
}

TEST_CASE("LastSeenGt survives a save/load round trip") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  Registry reg;
  Dispatcher disp(brain, reg);
  Clock clock;
  Rules rules(disp, &Clock::now, &clock);

  Rule r{};
  r.trigger_entity = 0x0010;
  r.trigger_attr = 0x50;
  r.op = core::CmpOp::LastSeenGt;
  r.operand = Value::make_u32(900);
  r.action_entity = 0x0020;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(false);
  REQUIRE(rules.add_rule(r));

  std::uint8_t buf[256];
  const std::size_t n = rules.save(buf, sizeof(buf));
  REQUIRE(n > 0);

  Rules loaded(disp, &Clock::now, &clock);
  REQUIRE(loaded.load(buf, n));
  REQUIRE(loaded.rule_count() == 1);
  const Rule* lr = loaded.rule_at(0);
  REQUIRE(lr != nullptr);
  CHECK(lr->op == core::CmpOp::LastSeenGt);
  CHECK(lr->operand.as_u32() == 900);
  CHECK(lr->trigger_entity == 0x0010);
  CHECK(lr->action_entity == 0x0020);
}
