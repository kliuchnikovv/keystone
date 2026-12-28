// What happens to an automation that comes due while a co-processor is not there.
//
// The case this is about: the Matter co-processor reboots into its commissioner image to add a
// device (docs/commissioner-swap.md) and back again when it is done. That is two reboots and up
// to a few minutes in which chip 0x02 and the Matter pseudo-chip 0x03 are either silent or in the
// middle of a fresh declaration cycle — and a declaration cycle drops the chip's entities until
// they are declared again (SPEC §4.4). A Zigbee device joining or leaving makes the coordinator
// say HELLO for the same reason, so chip 0x01 has the same gap on an ordinary day.
//
// Three questions, one test each:
//   - does an automation on a device of ANOTHER chip still run? (it must: the chips are separate
//     UARTs and the brain's own loop is not involved in the swap)
//   - what happens to one whose own device is unreachable? (the command goes out, nothing acks
//     it, and the desired state puts the device right when it comes back)
//   - what happens to one whose own device is momentarily NOT IN THE REGISTRY? (nothing can be
//     sent at all — so the automation must not be consumed by that attempt)
#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "core/automation_action.hpp"
#include "core/chip_monitor.hpp"
#include "core/command_dispatcher.hpp"
#include "core/entity_registry.hpp"
#include "core/in_memory_link.hpp"
#include "core/radio_coordinator.hpp"
#include "core/rule_engine.hpp"
#include "core/reconciler.hpp"
#include "core/schedule_table.hpp"
#include "core/state_machine.hpp"
#include "core/timer_table.hpp"
#include "core/uart_transport.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"
#include "hubproto/version.hpp"

using core::ActionReady;
using core::EntityRegistry;
using core::InMemoryLink;
using core::LocalTime;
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
using Coordinator = core::RadioCoordinator<Registry>;
using Schedules = core::ScheduleTable<4>;
using Timers = core::TimerTable<4>;
using Rec = core::Reconciler<Dispatcher>;

struct Clock {
  std::uint32_t t = 0;
  static std::uint32_t now(void* c) { return static_cast<Clock*>(c)->t; }
};

// 2026-10-12 is a Monday.
LocalTime mon(int h, int m) { return LocalTime{2026, 10, 12, h, m, 1}; }

// One switch per chip, as the co-processors declare them.
void declare_switch(UartTransport& chipbus, std::uint8_t chip, std::uint16_t entity,
                    std::uint8_t boot_id) {
  const std::array<AttrDecl, 1> attrs{{{0x01, ValueType::Bool, 0x07}}};
  std::array<std::uint8_t, 40> buf{};
  auto r = hubproto::encode_declare(entity, DeviceType::Switch, attrs.data(), 1, nullptr,
                                    buf.data(), buf.size());
  REQUIRE(r.ok);
  Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = MsgType::Declare;
  h.chip_id = chip;
  h.boot_id = boot_id;
  h.entity_id = entity;
  chipbus.publish(h, buf.data(), r.len);
  Header end = h;
  end.type = MsgType::DeclareEnd;
  end.entity_id = 0;
  chipbus.publish(end, nullptr, 0);
}

void say(UartTransport& chipbus, std::uint8_t chip, MsgType type, std::uint8_t boot_id) {
  Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = type;
  h.chip_id = chip;
  h.boot_id = boot_id;
  chipbus.publish(h, nullptr, 0);
}

// The hub as the brain wires it: registry, coordinator, state machine, dispatcher (with the
// liveness filter), desired state, and the two automation tables.
struct Hub {
  InMemoryLink la, lb;
  UartTransport brain{la}, chipbus{lb};
  Registry reg;
  Coordinator coord{brain, reg};
  core::StateMachine<Registry> sm{brain, reg};
  Dispatcher disp{brain, reg};
  Clock clock;
  core::ChipMonitor monitor{brain, &Clock::now, &clock};
  Rec rec{disp, &Clock::now, &clock};
  Schedules schedules;
  Timers timers;

  // What the co-processors did with the commands, and which chips answer at all.
  int commands[16] = {};
  bool last_on[16] = {};
  bool answering[16] = {};
  std::vector<CmdAckStatus> results;

  Hub() {
    InMemoryLink::connect(la, lb);
    chipbus.subscribe(&Hub::on_chip_msg, this);
    disp.set_alive_filter(&core::ChipMonitor::alive_thunk, &monitor);
    disp.on_send(&Rec::note_command_thunk, &rec);
    disp.on_result(
        [](void* ctx, std::uint16_t, std::uint16_t, std::uint8_t, CmdAckStatus s) {
          static_cast<Hub*>(ctx)->results.push_back(s);
        },
        this);
    sm.on_report(&Rec::on_report_thunk, &rec);
  }

  static void on_chip_msg(void* ctx, const Header& h, const std::uint8_t* p, std::size_t n) {
    auto* hub = static_cast<Hub*>(ctx);
    if (h.type != MsgType::Command || h.chip_id >= 16) return;
    hubproto::Command cmd{};
    REQUIRE(hubproto::decode_command(p, n, ValueType::Bool, cmd));
    ++hub->commands[h.chip_id];
    hub->last_on[h.chip_id] = cmd.value.as_bool();
    if (!hub->answering[h.chip_id]) return;  // the chip is in its other image: nothing acks
    std::uint8_t b[1];
    hubproto::encode_cmd_ack(CmdAckStatus::Ok, b, 1);
    Header ack{};
    ack.version = hubproto::kProtocolVersion;
    ack.type = MsgType::CmdAck;
    ack.chip_id = h.chip_id;
    ack.seq = h.seq;
    ack.entity_id = h.entity_id;
    hub->chipbus.publish(ack, b, 1);
  }

  // A chip boots and declares one switch.
  void chip_up(std::uint8_t chip, std::uint16_t entity, std::uint8_t boot_id) {
    answering[chip] = true;
    say(chipbus, chip, MsgType::Hello, boot_id);
    declare_switch(chipbus, chip, entity, boot_id);
  }

  void heartbeat(std::uint8_t chip, std::uint8_t boot_id) {
    say(chipbus, chip, MsgType::Heartbeat, boot_id);
  }

  // A chip puts its boot counter in every header (it is the hub's resync primitive, SPEC §4.4),
  // so a STATE must carry the same one its HELLO did — a different boot_id means "the chip
  // rebooted" and drops its entities.
  void report(std::uint8_t chip, std::uint16_t entity, bool on, std::uint8_t boot_id = 1) {
    const std::array<StateEntry, 1> e{{{0x01, Value::make_bool(on)}}};
    std::array<std::uint8_t, 16> buf{};
    auto r = hubproto::encode_state(entity, e.data(), 1, buf.data(), buf.size());
    REQUIRE(r.ok);
    Header h{};
    h.version = hubproto::kProtocolVersion;
    h.type = MsgType::State;
    h.chip_id = chip;
    h.boot_id = boot_id;
    h.entity_id = entity;
    chipbus.publish(h, buf.data(), r.len);
  }

  // What the brain's run_action() does: resolve the stored action against the registry, and only
  // then send. The return value is what tells the table whether the automation was carried out.
  bool run(std::uint16_t entity, std::uint8_t attr, const Value& stored) {
    Value v{};
    if (core::resolve_action(reg, entity, attr, stored, v) != ActionReady::Ok) return false;
    std::uint16_t seq = 0;
    return disp.send(entity, attr, v, clock.t, seq);
  }

  static bool on_schedule(void* ctx, std::size_t, const Schedules::Schedule& s) {
    return static_cast<Hub*>(ctx)->run(s.entity_id, s.attr_id, s.value);
  }
  static bool on_timer(void* ctx, std::size_t, std::uint16_t entity, std::uint8_t attr,
                       const Value& v) {
    return static_cast<Hub*>(ctx)->run(entity, attr, v);
  }
};

constexpr std::uint8_t kZigbee = 0x01;
constexpr std::uint8_t kThread = 0x02;
constexpr std::uint8_t kMatter = 0x03;
constexpr std::uint16_t kPlug = 0x0100;    // a Zigbee plug
constexpr std::uint16_t kLamp = 0x0300;    // a Matter device the hub commissioned itself

}  // namespace

TEST_CASE("a Zigbee schedule still runs while the Matter chip is in its commissioner image") {
  // The co-processor that carries Matter has rebooted into the other OTA slot. The Zigbee
  // coordinator is on its own UART and knows nothing about it, so the schedule must run.
  Hub h;
  h.chip_up(kZigbee, kPlug, 1);
  h.chip_up(kThread, 0x0002, 7);
  h.chip_up(kMatter, kLamp, 1);
  REQUIRE(h.schedules.add(kPlug, 0x01, Value::make_bool(true), 22, 0) == 0);

  // The swap: the Matter side goes quiet for a minute and a half and misses every heartbeat.
  h.answering[kThread] = h.answering[kMatter] = false;
  for (std::uint32_t t = 1000; t <= 90000; t += 1000) {
    h.clock.t = t;
    h.heartbeat(kZigbee, 1);  // the Zigbee chip keeps talking
    h.monitor.poll(t);
  }
  CHECK(h.monitor.info(kThread)->silent);
  CHECK(h.monitor.info(kMatter)->silent);
  CHECK_FALSE(h.monitor.info(kZigbee)->silent);

  CHECK(h.schedules.poll(mon(22, 0), &Hub::on_schedule, &h) == 1);
  CHECK(h.commands[kZigbee] == 1);
  CHECK(h.last_on[kZigbee] == true);
  REQUIRE(h.results.size() == 1);
  CHECK(h.results[0] == CmdAckStatus::Ok);
  CHECK(h.schedules.poll(mon(22, 1), &Hub::on_schedule, &h) == 0);  // once a day, as always
}

TEST_CASE("a schedule for the chip that is away fails fast and the device is put right later") {
  // The device is still in the registry (the brain has not heard a HELLO yet), so the command is
  // formed and remembered as the desired value — the chip just cannot answer. Nothing retries
  // into the void, and when the device turns up again the desired state corrects it.
  Hub h;
  h.chip_up(kMatter, kLamp, 1);
  h.report(kMatter, kLamp, false);
  REQUIRE(h.schedules.add(kLamp, 0x01, Value::make_bool(true), 22, 0) == 0);

  h.answering[kMatter] = false;
  for (std::uint32_t t = 1000; t <= 30000; t += 1000) {
    h.clock.t = t;
    h.monitor.poll(t);
  }
  REQUIRE(h.monitor.info(kMatter)->silent);

  CHECK(h.schedules.poll(mon(22, 0), &Hub::on_schedule, &h) == 1);
  CHECK(h.commands[kMatter] == 0);  // the liveness filter: no retries into the void
  REQUIRE(h.results.size() == 1);
  CHECK(h.results[0] == CmdAckStatus::Unreachable);
  CHECK(h.rec.desired().count() == 1);  // but the hub remembers what it asked for

  // The commissioning is over, the chip comes home and declares its devices again.
  h.answering[kMatter] = true;
  h.clock.t = 120000;
  h.chip_up(kMatter, kLamp, 1);
  h.report(kMatter, kLamp, false);  // the first value after the gap: not what was asked
  CHECK(h.commands[kMatter] == 1);
  CHECK(h.last_on[kMatter] == true);
}

TEST_CASE("a schedule that comes due in the declaration gap is not consumed by that attempt") {
  // The gap: HELLO has arrived, so the chip's entities are gone from the registry, and the
  // DECLAREs have not come yet. Nothing can be sent — not even as Unreachable — so the schedule
  // has to stay unfired and run as soon as the device is back, inside its late window.
  Hub h;
  h.chip_up(kMatter, kLamp, 1);
  REQUIRE(h.schedules.add(kLamp, 0x01, Value::make_bool(true), 22, 0) == 0);

  say(h.chipbus, kMatter, MsgType::Hello, 1);  // a fresh declaration cycle has begun
  REQUIRE(h.reg.find(kLamp) == nullptr);

  CHECK(h.schedules.poll(mon(22, 0), &Hub::on_schedule, &h) == 0);
  CHECK(h.commands[kMatter] == 0);
  CHECK(h.results.empty());
  CHECK(h.rec.desired().count() == 0);

  declare_switch(h.chipbus, kMatter, kLamp, 1);  // the chip answers the QUERY
  CHECK(h.schedules.poll(mon(22, 2), &Hub::on_schedule, &h) == 1);
  CHECK(h.commands[kMatter] == 1);
  CHECK(h.last_on[kMatter] == true);
  CHECK(h.schedules.poll(mon(22, 3), &Hub::on_schedule, &h) == 0);  // and not twice
}

TEST_CASE("a schedule gives up for the day once its late window has passed") {
  // The retry is bounded by the window that already exists: a schedule that could not run within
  // max_late_min is not replayed hours later.
  Hub h;
  h.chip_up(kMatter, kLamp, 1);
  REQUIRE(h.schedules.add(kLamp, 0x01, Value::make_bool(true), 22, 0) == 0);
  say(h.chipbus, kMatter, MsgType::Hello, 1);

  CHECK(h.schedules.poll(mon(22, 0), &Hub::on_schedule, &h) == 0);
  CHECK(h.schedules.poll(mon(22, 11), &Hub::on_schedule, &h) == 0);  // too late now
  declare_switch(h.chipbus, kMatter, kLamp, 1);
  CHECK(h.schedules.poll(mon(22, 12), &Hub::on_schedule, &h) == 0);
  CHECK(h.commands[kMatter] == 0);
  // The next day it runs normally.
  CHECK(h.schedules.poll(LocalTime{2026, 10, 13, 22, 0, 2}, &Hub::on_schedule, &h) == 1);
}

TEST_CASE("a timer that comes due in the declaration gap is not deleted by that attempt") {
  Hub h;
  h.chip_up(kZigbee, kPlug, 1);
  REQUIRE(h.timers.schedule(kPlug, 0x01, Value::make_bool(false), 1000, 0) == 0);

  say(h.chipbus, kZigbee, MsgType::Hello, 1);  // a device joined: the coordinator re-declares
  REQUIRE(h.reg.find(kPlug) == nullptr);

  h.clock.t = 1500;
  CHECK(h.timers.poll(1500, 0, &Hub::on_timer, &h) == 0);
  CHECK(h.commands[kZigbee] == 0);
  CHECK(h.timers.active_count() == 1);  // still there

  declare_switch(h.chipbus, kZigbee, kPlug, 1);
  h.clock.t = 2000;
  CHECK(h.timers.poll(2000, 0, &Hub::on_timer, &h) == 1);
  CHECK(h.commands[kZigbee] == 1);
  CHECK(h.last_on[kZigbee] == false);
  CHECK(h.timers.active_count() == 0);
}

TEST_CASE("a timer whose device never comes back is dropped, not retried forever") {
  Hub h;
  h.chip_up(kZigbee, kPlug, 1);
  REQUIRE(h.timers.schedule(kPlug, 0x01, Value::make_bool(false), 1000, 0) == 0);
  say(h.chipbus, kZigbee, MsgType::Hello, 1);

  CHECK(h.timers.poll(1500, 0, &Hub::on_timer, &h) == 0);
  CHECK(h.timers.active_count() == 1);
  // Ten minutes later it is given up on — the same patience a schedule has.
  CHECK(h.timers.poll(1000 + Timers::kDefaultGiveUpMs + 1, 0, &Hub::on_timer, &h) == 0);
  CHECK(h.timers.active_count() == 0);
  CHECK(h.timers.take_pruned());
  CHECK(h.commands[kZigbee] == 0);
}

TEST_CASE("resolve_action answers for every shape of a stored action") {
  Hub h;
  h.chip_up(kZigbee, kPlug, 1);
  Value out{};
  CHECK(core::resolve_action(h.reg, kPlug, 0x01, Value::make_bool(true), out) == ActionReady::Ok);
  CHECK(out == Value::make_bool(true));
  // A toggle needs a live value.
  CHECK(core::resolve_action(h.reg, kPlug, 0x01, core::toggle_value(), out) == ActionReady::NoState);
  h.report(kZigbee, kPlug, true);
  CHECK(core::resolve_action(h.reg, kPlug, 0x01, core::toggle_value(), out) == ActionReady::Ok);
  CHECK(out == Value::make_bool(false));
  // An attribute that is not there, and a device that is not there.
  CHECK(core::resolve_action(h.reg, kPlug, 0x42, Value::make_bool(true), out) == ActionReady::NoEntity);
  CHECK(core::resolve_action(h.reg, 0x0999, 0x01, Value::make_bool(true), out) == ActionReady::NoEntity);
  // A value that does not fit the attribute (a device that changed shape under a stored action).
  CHECK(core::resolve_action(h.reg, kPlug, 0x01, Value::make_u16(50), out) == ActionReady::BadType);
}

// ---- rules ------------------------------------------------------------------------------------
// A rule is edge-triggered, so it cannot be "retried" the way a schedule is — but it must not
// spend its cool-down (nor tell the history it fired) on an action that nothing can send.
namespace {

struct FakeDisp {
  int sent = 0;
  bool send(std::uint16_t, std::uint8_t, const Value&, std::uint32_t, std::uint16_t& seq) {
    ++sent;
    seq = static_cast<std::uint16_t>(sent);
    return true;
  }
};
using Engine = core::RuleEngine<FakeDisp, 4>;

struct RuleEnv {
  std::uint32_t now_ms = 1000;
  bool target_there = true;
  int fires = 0;
};
std::uint32_t rule_now(void* c) { return static_cast<RuleEnv*>(c)->now_ms; }

}  // namespace

TEST_CASE("a rule whose target is away stays quiet and keeps its cool-down for later") {
  FakeDisp disp;
  RuleEnv env;
  Engine eng{disp, &rule_now, &env};
  eng.set_ready_check(
      [](void* ctx, std::uint16_t, std::uint8_t, const Value&) {
        return static_cast<RuleEnv*>(ctx)->target_there;
      },
      &env);
  eng.set_fire_hook([](void* ctx, std::size_t, const core::Rule&) { ++static_cast<RuleEnv*>(ctx)->fires; },
                    &env);

  core::Rule r{};
  r.trigger_entity = kPlug;
  r.trigger_attr = 0x01;
  r.op = core::CmpOp::Eq;
  r.operand = Value::make_bool(true);
  r.action_entity = kLamp;
  r.action_attr = 0x01;
  r.action_value = Value::make_bool(true);
  r.cooldown_s = 600;
  REQUIRE(eng.add_rule(r));

  env.target_there = false;  // the Matter chip is in its commissioner image
  Engine::on_state_change(&eng, kPlug, 0x01, Value::make_bool(true));
  CHECK(disp.sent == 0);
  CHECK(env.fires == 0);  // the history is not told it fired, because it did not

  // Ten minutes of cool-down were NOT spent: the next trigger, with the device back, acts.
  env.target_there = true;
  env.now_ms = 2000;
  Engine::on_state_change(&eng, kPlug, 0x01, Value::make_bool(true));
  CHECK(disp.sent == 1);
  CHECK(env.fires == 1);
  // And now the cool-down does hold it.
  env.now_ms = 3000;
  Engine::on_state_change(&eng, kPlug, 0x01, Value::make_bool(true));
  CHECK(disp.sent == 1);
}
