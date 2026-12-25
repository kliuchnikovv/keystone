#include <doctest/doctest.h>

#include <array>
#include <set>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/app_requests.hpp"
#include "core/button_map.hpp"
#include "core/entity_registry.hpp"
#include "core/group_table.hpp"
#include "core/rule_engine.hpp"
#include "core/schedule_table.hpp"
#include "core/timer_table.hpp"

using namespace core;
using namespace core::app;
using hubproto::Value;
using hubproto::ValueType;

namespace {

struct FakeDisp {
  bool send(std::uint16_t, std::uint8_t, const Value&, std::uint32_t, std::uint16_t&) { return true; }
};
using Registry = EntityRegistry<>;
using Engine = RuleEngine<FakeDisp, 4>;
using Sched = ScheduleTable<4>;
using Timers = TimerTable<4>;
using Reader = BasicJsonReader<192>;

void declare(Registry& reg, std::uint8_t chip, std::uint16_t id, hubproto::DeviceType dt,
             std::vector<hubproto::AttrDecl> attrs) {
  std::array<std::uint8_t, 64> buf{};
  auto r = hubproto::encode_declare(id, dt, attrs.data(), static_cast<std::uint8_t>(attrs.size()), nullptr, buf.data(), buf.size());
  REQUIRE(r.ok);
  hubproto::DeclareView v{};
  REQUIRE(hubproto::decode_declare(buf.data(), r.len, v));
  REQUIRE(reg.declare(chip, v));
}

struct Home {
  Registry reg;
  FakeDisp disp;
  Engine rules{disp, nullptr, nullptr};
  Sched sched;
  Timers timers;
  core::SceneTable<3, 4> scenes;
  core::ButtonMap<4> buttons;
  core::GroupTable<4, 4> groups;
  std::set<std::uint8_t> busy_ids;  // scene ids a schedule/timer/rule uses (what the brain computes)
  std::vector<std::string> sent;  // what scene.apply dispatched, as "entity:attr"

  Home() {
    declare(reg, 1, 0x0100, hubproto::DeviceType::Switch,
            {{0x01, ValueType::Bool, 0x07}, {0x13, ValueType::U16, 0x05}});
    declare(reg, 1, 0x0101, hubproto::DeviceType::Light,
            {{0x01, ValueType::Bool, 0x07}, {0x02, ValueType::U8, 0x07}});
    declare(reg, 1, 0x0102, hubproto::DeviceType::Occupancy, {{0x50, ValueType::Bool, 0x05}});
    declare(reg, 1, 0x0103, hubproto::DeviceType::Switch, {{0x01, ValueType::Bool, 0x05}});  // read-only on/off
    declare(reg, 1, 0x0001, hubproto::DeviceType::Chip, {{0x71, ValueType::U32, 0x05}});     // chip self entity
    declare(reg, 1, 0x0104, hubproto::DeviceType::Button, {{0x60, ValueType::Enum8, 0x05}});  // a remote
  }

  // Parse a whole request frame, as the hub does, and hand its args to `op`.
  template <typename Fn>
  Outcome call(const std::string& args_json, Fn op) {
    const std::string frame = R"({"type":"req","id":1,"op":"x","args":)" + args_json + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    return op(r, m.args);
  }
  Outcome name_set(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::name_set(reg, r, g); }); }
  Outcome name_clear(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::name_clear(reg, r, g); }); }
  Outcome room_set(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::room_set(reg, r, g); }); }
  Outcome room_clear(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::room_clear(reg, r, g); }); }
  Outcome icon_set(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::icon_set(reg, r, g); }); }
  Outcome icon_clear(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::icon_clear(reg, r, g); }); }
  Outcome scene_put(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::scene_put(reg, scenes, r, g); }); }
  Outcome scene_del(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::scene_del(scenes, r, g, [&](std::uint8_t id) { return busy_ids.count(id) != 0; }); }); }
  Outcome scene_apply(const std::string& a, bool accept = true) {
    return call(a, [&](Reader& r, int g) {
      return core::app::scene_apply(reg, scenes, r, g, [&](std::uint16_t e, std::uint8_t at, const Value&) {
        sent.push_back(std::to_string(e) + ":" + std::to_string(at));
        return accept;
      });
    });
  }
  core::IdSpace ids;
  Outcome auto_add(const std::string& a, std::int32_t today = 0) {
    return call(a, [&](Reader& r, int g) {
      return core::app::automation_add(reg, scenes, groups, rules, sched, timers, ids, r, g,
                                       5000, 1000000, today);
    });
  }
  Outcome auto_set(const std::string& a, std::int32_t today = 0) {
    return call(a, [&](Reader& r, int g) {
      return core::app::automation_set(reg, scenes, groups, rules, sched, timers, ids, r, g,
                                       5000, 1000000, today);
    });
  }
  Outcome auto_del(const std::string& a) {
    return call(a, [&](Reader& r, int g) { return core::app::automation_del(rules, sched, timers, r, g); });
  }
  Outcome auto_enable(const std::string& a) {
    return call(a, [&](Reader& r, int g) { return core::app::automation_enable(rules, sched, timers, r, g); });
  }
  Outcome button_set(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::button_set(reg, buttons, scenes, groups, r, g); }); }
  std::uint8_t put_id = 0;
  Outcome group_put(const std::string& a) {
    return call(a, [&](Reader& r, int g) { return core::app::group_put(reg, groups, r, g, put_id); });
  }
  Outcome group_del(const std::string& a) {
    return call(a, [&](Reader& r, int g) {
      return core::app::group_del(groups, r, g, [&](std::uint8_t id) { return buttons.uses_group(id); });
    });
  }
  // Which members the hub believes are on; absent = the hub has no value yet.
  std::vector<std::pair<std::uint16_t, bool>> known;
  bool accept_group = true;
  Outcome group_apply(const std::string& a) {
    return call(a, [&](Reader& r, int g) {
      return core::app::group_apply(
          reg, groups, r, g,
          [&](std::uint16_t e, bool& on) {
            for (const auto& kv : known) {
              if (kv.first == e) { on = kv.second; return true; }
            }
            return false;
          },
          [&](std::uint16_t e, std::uint8_t at, const Value&) {
            sent.push_back(std::to_string(e) + ":" + std::to_string(at));
            return accept_group;
          });
    });
  }
  Outcome button_clear(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::button_clear(reg, buttons, r, g); }); }
  Outcome button_bind(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::button_bind(reg, buttons, r, g); }); }
  Outcome button_unbind(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::button_unbind(reg, buttons, r, g); }); }
  std::uint8_t bound_gid = 0;
  Outcome button_bind_group(const std::string& a) {
    return call(a, [&](Reader& r, int g) {
      return core::app::button_bind_group(reg, buttons, groups, r, g, bound_gid);
    });
  }
  std::uint16_t learned = 0;
  Outcome button_learn(const std::string& a) { return call(a, [&](Reader& r, int g) { return core::app::button_learn(reg, r, g, learned); }); }
  // The device has been heard to send these codes; the hub learns them from real presses.
  void heard(hubproto::attr::ButtonEvent ev) { buttons.note_seen(0x0104, ev); }
};

const char* kRule = R"({"when":{"entity":258,"attr":80,"op":"==","value":true},)"
                    R"("then":[{"entity":257,"attr":1,"value":true}],)"
                    R"("between":{"from":"18:00","to":"23:00"},)"
                    R"("and":{"entity":256,"attr":19,"op":">","value":1},"cooldown_s":300})";

}  // namespace

// ---- names ---------------------------------------------------------------------------

TEST_CASE("name.set names a device, replaces a name, and name.clear removes it") {
  Home h;
  auto o = h.name_set(R"({"entity":256,"name":"plug1"})");
  CHECK(o.ok);
  CHECK(std::string(h.reg.name_of(0x0100)) == "plug1");
  CHECK(h.name_set(R"({"entity":256,"name":"kitchen_2"})").ok);
  CHECK(std::string(h.reg.name_of(0x0100)) == "kitchen_2");
  CHECK(h.name_set(R"({"entity":256,"name":"kitchen_2"})").ok);  // same name again is fine
  CHECK(h.name_clear(R"({"entity":256})").ok);
  CHECK(h.reg.name_of(0x0100) == nullptr);
}

TEST_CASE("name.set accepts a name a person can read") {
  Home h;
  CHECK(h.name_set(R"({"entity":256,"name":"Living room"})").ok);
  CHECK(std::string(h.reg.name_of(0x0100)) == "Living room");
  CHECK(h.name_set(R"({"entity":256,"name":"Kitchen lamp"})").ok);   // a space is fine
  CHECK(h.name_set(R"({"entity":256,"name":"Plug_2"})").ok);          // the old style still works
  CHECK(h.name_set(R"({"entity":256,"name":"1plug"})").ok);            // a digit may start it
  CHECK(h.name_set(R"j({"entity":256,"name":"Lamp (main)"})j").ok);     // punctuation is fine
  CHECK(h.name_set(R"({"entity":256,"name":"Кухня розетка"})").ok);   // Cyrillic counts as one character
  CHECK(h.name_set(R"({"entity":256,"name":"abcdefghijklmno"})").ok);  // exactly 15
}

TEST_CASE("name.set rejects bad names, duplicates and unknown or chip entities") {
  Home h;
  REQUIRE(h.name_set(R"({"entity":256,"name":"plug1"})").ok);
  struct Case { const char* args; Err err; };
  const Case bad[] = {
      {R"({"entity":257,"name":"plug1"})", Err::BadArgs},                      // in use
      {R"({"entity":257,"name":"0x10"})", Err::BadArgs},                       // would look like an id
      {R"({"entity":257,"name":"123"})", Err::BadArgs},                        // only digits
      {R"({"entity":257,"name":""})", Err::BadArgs},
      {R"({"entity":257,"name":" lead"})", Err::BadArgs},                      // a space at the edge
      {R"({"entity":257,"name":"trail "})", Err::BadArgs},
      {R"({"entity":257,"name":"abcdefghijklmnop"})", Err::BadArgs},           // 16 characters
      {R"({"entity":257,"name":"Кухня розетка длинная"})", Err::BadArgs},      // too many characters
      {R"({"entity":257,"name":"bad/name"})", Err::BadArgs},                   // not a name character
      {R"({"entity":257,"name":"tab\there"})", Err::BadArgs},                  // a control character
      {R"({"entity":257,"name":7})", Err::BadArgs},
      {R"({"entity":257})", Err::BadArgs},
      {R"({"name":"x"})", Err::BadArgs},
      {R"({"entity":"a","name":"x"})", Err::BadArgs},
      {R"({"entity":99999,"name":"x"})", Err::BadArgs},
      {R"({"entity":4660,"name":"ghost"})", Err::NotFound},
      {R"({"entity":1,"name":"chipname"})", Err::NotFound},                    // chips are not devices
  };
  for (const auto& c : bad) {
    CAPTURE(std::string(c.args));
    const auto o = h.name_set(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.name_set(R"({"entity":257,"name":"abcd fghijklmno"})").ok);  // exactly 15 characters
  CHECK(h.name_clear(R"({"entity":4660})").err == Err::NotFound);
  Reader r;  // a request with no args object at all
  CHECK(name_set(h.reg, r, -1).err == Err::BadArgs);
}

// ---- rooms -----------------------------------------------------------------------------

TEST_CASE("room.set puts a device in a room, room.clear takes it out") {
  Home h;
  auto o = h.room_set(R"({"entity":256,"room":"Kitchen"})");
  CHECK(o.ok);
  CHECK(std::string(h.reg.room_of(0x0100)) == "Kitchen");

  // A second device in the same room: unlike a name, a room is shared.
  CHECK(h.room_set(R"({"entity":257,"room":"Kitchen"})").ok);
  CHECK(std::string(h.reg.room_of(0x0101)) == "Kitchen");

  // The device moves.
  CHECK(h.room_set(R"({"entity":256,"room":"Hallway"})").ok);
  CHECK(std::string(h.reg.room_of(0x0100)) == "Hallway");

  CHECK(h.room_clear(R"({"entity":256})").ok);
  CHECK(h.reg.room_of(0x0100) == nullptr);
  CHECK(std::string(h.reg.room_of(0x0101)) == "Kitchen");
}

TEST_CASE("room.set accepts a room a person can read") {
  Home h;
  CHECK(h.room_set(R"({"entity":256,"room":"Living room"})").ok);
  CHECK(h.room_set(R"({"entity":256,"room":"Кухня"})").ok);
  CHECK(h.room_set(R"({"entity":256,"room":"Kids room"})").ok);
}

TEST_CASE("room.set rejects bad rooms and unknown or chip entities") {
  Home h;
  struct Case { const char* args; Err err; };
  const Case bad[] = {
      {R"({"entity":256,"room":""})", Err::BadArgs},
      {R"({"entity":256,"room":" lead"})", Err::BadArgs},
      {R"({"entity":256,"room":"trail "})", Err::BadArgs},
      {R"({"entity":256,"room":"bad/room"})", Err::BadArgs},
      {R"({"entity":256,"room":7})", Err::BadArgs},
      {R"({"entity":256})", Err::BadArgs},
      {R"({"room":"Kitchen"})", Err::BadArgs},
      {R"({"entity":99999,"room":"Kitchen"})", Err::BadArgs},
      {R"({"entity":4660,"room":"Kitchen"})", Err::NotFound},
      {R"({"entity":1,"room":"Kitchen"})", Err::NotFound},   // chips are not devices
  };
  for (const auto& c : bad) {
    CAPTURE(std::string(c.args));
    const auto o = h.room_set(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.room_clear(R"({"entity":4660})").err == Err::NotFound);
  // A chip is a radio, not a device: it is not in a room either.
  CHECK(h.room_clear(R"({"entity":1})").err == Err::NotFound);
}

// ---- icons -----------------------------------------------------------------------------

TEST_CASE("icon.set says what a device is for, icon.clear forgets it") {
  Home h;
  auto o = h.icon_set(R"({"entity":256,"icon":"kettle"})");
  CHECK(o.ok);
  CHECK(std::string(h.reg.icon_of(0x0100)) == "kettle");

  // Two sockets may hold the same kind of thing.
  CHECK(h.icon_set(R"({"entity":257,"icon":"kettle"})").ok);
  CHECK(std::string(h.reg.icon_of(0x0101)) == "kettle");

  // The person plugs something else in.
  CHECK(h.icon_set(R"({"entity":256,"icon":"air-conditioner"})").ok);
  CHECK(std::string(h.reg.icon_of(0x0100)) == "air-conditioner");

  CHECK(h.icon_clear(R"({"entity":256})").ok);
  CHECK(h.reg.icon_of(0x0100) == nullptr);
  CHECK(std::string(h.reg.icon_of(0x0101)) == "kettle");
}

TEST_CASE("icon.set takes a slug the hub has never heard of") {
  // The set of glyphs grows in the app, not in the firmware: an unknown slug is
  // stored as it came and an older app falls back to the device type.
  Home h;
  CHECK(h.icon_set(R"({"entity":256,"icon":"sous-vide"})").ok);
  CHECK(std::string(h.reg.icon_of(0x0100)) == "sous-vide");
}

TEST_CASE("icon.set rejects what is not a slug, and unknown or chip entities") {
  Home h;
  struct Case { const char* args; Err err; };
  const Case bad[] = {
      {R"({"entity":256,"icon":""})", Err::BadArgs},
      {R"({"entity":256,"icon":"Kettle"})", Err::BadArgs},        // upper case
      {R"({"entity":256,"icon":"tea kettle"})", Err::BadArgs},    // a space
      {R"({"entity":256,"icon":"3d-printer"})", Err::BadArgs},    // starts with a digit
      {R"({"entity":256,"icon":"kettle-"})", Err::BadArgs},       // trailing dash
      {R"({"entity":256,"icon":"чайник"})", Err::BadArgs},        // not ASCII
      {R"({"entity":256,"icon":"washing-machine-x"})", Err::BadArgs},  // too long
      {R"({"entity":256,"icon":7})", Err::BadArgs},
      {R"({"entity":256})", Err::BadArgs},
      {R"({"icon":"kettle"})", Err::BadArgs},
      {R"({"entity":99999,"icon":"kettle"})", Err::BadArgs},
      {R"({"entity":4660,"icon":"kettle"})", Err::NotFound},
      {R"({"entity":1,"icon":"kettle"})", Err::NotFound},   // chips are not devices
  };
  for (const auto& c : bad) {
    CAPTURE(std::string(c.args));
    const auto o = h.icon_set(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.reg.icon_of(0x0100) == nullptr);

  // Clearing an entity the hub does not have is not found either.
  CHECK(h.icon_clear(R"({"entity":4660})").err == Err::NotFound);
  CHECK(h.icon_clear(R"({"entity":1})").err == Err::NotFound);
}

TEST_CASE("room.set puts a Matter device in a room") {
  Home h;
  // The hub's Matter bridge has no UART of its own, so its devices hang off the
  // pseudo-chip — that does not make them chips, and they live in rooms like any other.
  declare(h.reg, 3, 0x0300, hubproto::DeviceType::Light, {{0x01, ValueType::Bool, 0x07}});
  CHECK(h.room_set(R"({"entity":768,"room":"Kitchen"})").ok);
  CHECK(std::string(h.reg.room_of(0x0300)) == "Kitchen");
}

// ---- rules ---------------------------------------------------------------------------

TEST_CASE("a rule is built with every constraint") {
  Home h;
  const auto o = h.auto_add(kRule);
  REQUIRE(o.ok);
  CHECK((o.has_index && o.index == 1));
  REQUIRE(h.rules.rule_count() == 1);
  const Rule* r = h.rules.rule_at(0);
  CHECK((r->trigger_entity == 258 && r->trigger_attr == 0x50));
  CHECK(r->op == CmpOp::Eq);
  CHECK(r->operand == Value::make_bool(true));
  CHECK((r->actions.first().entity == 257 && r->actions.first().attr == 1));
  CHECK(r->actions.first().value == Value::make_bool(true));
  CHECK((r->window_start == 18 * 60 && r->window_end == 23 * 60));
  CHECK(r->has_cond);
  CHECK((r->cond_entity == 256 && r->cond_attr == 0x13 && r->cond_op == CmpOp::Gt));
  CHECK(r->cond_operand == Value::make_u16(1));
  CHECK(r->cooldown_s == 300);
}

TEST_CASE("a bare 'any' rule, extra fields ignored, chip telemetry as trigger") {
  Home h;
  auto o = h.auto_add(R"({"when":{"entity":1,"attr":113,"op":"any"},"then":[{"entity":257,"attr":2,"value":200}],"note":"hi"})");
  REQUIRE(o.ok);
  const Rule* r = h.rules.rule_at(0);
  CHECK(r->op == CmpOp::Always);
  CHECK(r->operand.type == ValueType::U32);  // typed after the trigger attribute
  CHECK(r->actions.first().value == Value::make_u8(200));
  CHECK(r->window_start == kNoWindow);
  CHECK_FALSE(r->has_cond);
  CHECK(r->cooldown_s == 0);
  CHECK(h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"any"},"then":[{"entity":257,"attr":1,"value":false}]})").index == 2);
}

TEST_CASE("a rule rejects what the console would let through, and what makes no sense") {
  Home h;
  const std::string w = R"("when":{"entity":258,"attr":80,"op":"==","value":true})";
  const std::string t = R"("then":[{"entity":257,"attr":1,"value":true}])";
  struct Case { std::string args; Err err; };
  const std::vector<Case> bad = {
      {"{" + w + "}", Err::BadArgs},                                                      // no then
      {"{" + t + "}", Err::BadArgs},                                                      // no when
      {"{}", Err::BadArgs},
      {R"({"when":{"entity":258,"attr":80,"op":"==","value":1},)" + t + "}", Err::BadArgs},  // bool vs number
      {R"({"when":{"entity":258,"attr":80,"op":"==",)" + t.substr(0, 0) + R"("x":1},)" + t + "}", Err::BadArgs},  // no value
      {R"({"when":{"entity":258,"attr":80,"op":"=~","value":true},)" + t + "}", Err::BadArgs},
      {R"({"when":{"entity":4660,"attr":80,"op":"any"},)" + t + "}", Err::NotFound},
      {R"({"when":{"entity":258,"attr":99,"op":"any"},)" + t + "}", Err::NotFound},
      {"{" + w + R"(,"then":[{"entity":4660,"attr":1,"value":true}]})", Err::NotFound},
      {"{" + w + R"(,"then":[{"entity":257,"attr":99,"value":true}]})", Err::NotFound},
      {"{" + w + R"(,"then":[{"entity":256,"attr":19,"value":5}]})", Err::ReadOnly},           // power_w is read-only
      {"{" + w + R"(,"then":[{"entity":259,"attr":1,"value":true}]})", Err::ReadOnly},         // read-only on_off
      {"{" + w + R"(,"then":[{"entity":1,"attr":113,"value":5}]})", Err::NotFound},            // chips cannot be commanded
      {"{" + w + R"(,"then":[{"entity":257,"attr":2,"value":300}]})", Err::BadArgs},           // u8 range
      {"{" + w + "," + t + R"(,"between":{"from":"10:00","to":"10:00"}})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"between":{"from":"24:00","to":"10:00"}})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"between":{"from":"9:00","to":"10:00"}})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"between":{"from":"09:00"}})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"and":{"entity":256,"attr":19,"op":"any","value":1}})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"and":{"entity":256,"attr":19,"op":">","value":true}})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"and":{"entity":4660,"attr":19,"op":">","value":1}})", Err::NotFound},
      {"{" + w + "," + t + R"(,"cooldown_s":0})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"cooldown_s":65536})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"cooldown_s":"60"})", Err::BadArgs},
      {"{" + w + "," + t + R"(,"cooldown_s":1.5})", Err::BadArgs},
  };
  for (const auto& c : bad) {
    CAPTURE(c.args);
    const auto o = h.auto_add(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.rules.rule_count() == 0);  // nothing half-added
}

TEST_CASE("rule table limit and automation.del") {
  Home h;
  std::vector<std::int64_t> made;
  for (int i = 0; i < 4; ++i) {
    const auto o = h.auto_add(kRule);
    REQUIRE(o.ok);
    made.push_back(o.index);
  }
  CHECK(h.auto_add(kRule).err == Err::TableFull);
  CHECK(h.auto_del("{\"id\":" + std::to_string(made[1]) + "}").ok);
  CHECK(h.rules.rule_count() == 3);
  CHECK(h.auto_del("{\"id\":" + std::to_string(made[1]) + "}").err == Err::NotFound);
  CHECK(h.auto_del(R"({"id":-1})").err == Err::BadArgs);
  CHECK(h.auto_del(R"({"id":"0"})").err == Err::BadArgs);
  CHECK(h.auto_del(R"({})").err == Err::BadArgs);
}

// ---- schedules -----------------------------------------------------------------------

TEST_CASE("a schedule: days as a word, a list, or omitted; toggle is the U8 2 convention") {
  Home h;
  auto o = h.auto_add(R"({"time":"22:00","days":"weekdays","then":[{"entity":256,"action":"off"}]})");
  REQUIRE(o.ok);
  CHECK(o.index == 0);
  const auto* s = h.sched.get(0);
  CHECK((s->actions.first().entity == 256 && s->actions.first().attr == 1 && s->minute_of_day == 22 * 60));
  CHECK(s->weekdays == kWeekdays);
  CHECK(s->actions.first().value == Value::make_bool(false));

  REQUIRE(h.auto_add(R"({"time":"06:30","days":["mon","fri"],"then":[{"entity":257,"action":"toggle"}]})").ok);
  CHECK(h.sched.get(1)->weekdays == ((1u << 1) | (1u << 5)));
  CHECK(h.sched.get(1)->actions.first().value == Value::make_u8(2));

  REQUIRE(h.auto_add(R"({"time":"07:00","then":[{"entity":257,"action":"on"}]})").ok);  // days omitted
  CHECK(h.sched.get(2)->weekdays == kEveryDay);
}

TEST_CASE("a date makes a one-off; it excludes days and cannot be in the past") {
  Home h;
  const std::int32_t today = core::civil_day_number(2026, 10, 12);
  auto o = h.auto_add(R"({"time":"19:00","date":"2026-10-20","then":[{"entity":256,"action":"on"}]})", today);
  REQUIRE(o.ok);
  const auto* s = h.sched.find_by_id(static_cast<std::uint8_t>(o.index));
  CHECK(s->once_day == core::civil_day_number(2026, 10, 20));
  CHECK(s->minute_of_day == 19 * 60);
  REQUIRE(h.auto_add(R"({"time":"19:00","date":"2026-10-12","then":[{"entity":256,"action":"on"}]})", today).ok);  // today is fine
  CHECK(h.auto_add(R"({"time":"19:00","date":"2026-10-11","then":[{"entity":256,"action":"on"}]})", today).err == Err::BadArgs);
  CHECK(h.auto_add(R"({"time":"19:00","date":"2026-10-11","then":[{"entity":256,"action":"on"}]})").ok);  // clock unknown: not judged
  CHECK(h.auto_add(R"({"time":"19:00","date":"2026-10-20","days":"daily","then":[{"entity":256,"action":"on"}]})", today).err == Err::BadArgs);
  CHECK(h.auto_add(R"({"time":"19:00","date":"2026-02-30","then":[{"entity":256,"action":"on"}]})", today).err == Err::BadArgs);
  CHECK(h.auto_add(R"({"time":"19:00","date":"tomorrow","then":[{"entity":256,"action":"on"}]})", today).err == Err::BadArgs);
  CHECK(h.auto_add(R"({"time":"19:00","date":20261020,"then":[{"entity":256,"action":"on"}]})", today).err == Err::BadArgs);
}

TEST_CASE("a schedule rejects bad input and reuse freed slots") {
  Home h;
  const char* good = R"("time":"22:00","days":"daily","then":[{"entity":256,"action":"off"}])";
  struct Case { const char* args; Err err; };
  const Case bad[] = {
      {R"({"time":"24:00","days":"daily","then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"time":"9:30","days":"daily","then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"time":"22:60","days":"daily","then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"days":"daily","then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"time":"22:00","days":"someday","then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"time":"22:00","days":[],"then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"time":"22:00","days":["funday"],"then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"time":"22:00","days":5,"then":[{"entity":256,"action":"off"}]})", Err::BadArgs},
      {R"({"time":"22:00","days":"daily","then":[{"entity":256,"action":"dim"}]})", Err::BadArgs},
      {R"({"time":"22:00","days":"daily","entity":256})", Err::BadArgs},
      {R"({"time":"22:00","days":"daily","action":"off"})", Err::BadArgs},
      {R"({"time":"22:00","days":"daily","then":[{"entity":258,"action":"off"}]})", Err::BadArgs},   // sensor: no on/off
      {R"({"time":"22:00","days":"daily","then":[{"entity":259,"action":"off"}]})", Err::BadArgs},   // read-only on/off
      {R"({"time":"22:00","days":"daily","then":[{"entity":1,"action":"off"}]})", Err::NotFound},    // chip
      {R"({"time":"22:00","days":"daily","then":[{"entity":4660,"action":"off"}]})", Err::NotFound},
  };
  for (const auto& c : bad) {
    CAPTURE(c.args);
    const auto o = h.auto_add(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.sched.active_count() == 0);

  for (int i = 0; i < 4; ++i) REQUIRE(h.auto_add(std::string("{") + good + "}").ok);
  CHECK(h.auto_add(std::string("{") + good + "}").err == Err::TableFull);
  const std::int64_t third = h.sched.get(2)->id;
  CHECK(h.auto_del("{\"id\":" + std::to_string(third) + "}").ok);
  const auto again = h.auto_add(std::string("{") + good + "}");
  REQUIRE(again.ok);            // the freed slot comes back
  CHECK(again.index != third);  // its number does not
  CHECK(h.auto_del(R"({"id":99})").err == Err::NotFound);
  CHECK(h.auto_del(R"({"id":-1})").err == Err::BadArgs);
}

// ---- timers --------------------------------------------------------------------------

TEST_CASE("a timer takes its delay from the step, and delete removes it") {
  Home h;
  auto o = h.auto_add(R"({"then":[{"entity":256,"action":"off","after":600}]})");
  REQUIRE(o.ok);
  const auto* t = h.timers.get(0);
  REQUIRE(t != nullptr);
  CHECK((t->action.entity == 256 && t->action.attr == 1));
  CHECK(t->action.value == Value::make_bool(false));
  CHECK(t->when_monotonic_ms == 5000u + 600000u);
  CHECK((t->has_wall_deadline && t->deadline_epoch_s == 1000000u + 600u));
  REQUIRE(h.auto_add(R"({"then":[{"entity":257,"action":"toggle","after":1}]})").ok);
  CHECK(h.timers.get(1)->action.value == Value::make_u8(2));
  CHECK(h.auto_del("{\"id\":" + std::to_string(o.index) + "}").ok);
  CHECK(h.timers.get(0) == nullptr);
  CHECK(h.auto_del("{\"id\":" + std::to_string(o.index) + "}").err == Err::NotFound);
  CHECK(h.auto_del(R"({"id":"x"})").err == Err::BadArgs);
}

TEST_CASE("a timer rejects bad delays, actions and targets; the table has a limit") {
  Home h;
  struct Case { const char* args; Err err; };
  const Case bad[] = {
      {R"({"then":[{"entity":256,"action":"on","after":0}]})", Err::BadArgs},
      {R"({"then":[{"entity":256,"action":"on","after":-5}]})", Err::BadArgs},
      {R"({"then":[{"entity":256,"action":"on","after":604801}]})", Err::BadArgs},
      {R"({"then":[{"entity":256,"action":"on","after":1.5}]})", Err::BadArgs},
      {R"({"then":[{"entity":256,"action":"on","after":"60"}]})", Err::BadArgs},
      {R"({"then":[{"entity":256,"action":"on"}]})", Err::BadArgs},
      {R"({"then":[{"entity":256,"action":"blink","after":5}]})", Err::BadArgs},
      {R"({"then":[{"entity":258,"action":"on","after":5}]})", Err::BadArgs},
      {R"({"then":[{"entity":4660,"action":"on","after":5}]})", Err::NotFound},
      {R"({"then":[{"entity":1,"action":"on","after":5}]})", Err::NotFound},
  };
  for (const auto& c : bad) {
    CAPTURE(c.args);
    const auto o = h.auto_add(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.auto_add(R"({"then":[{"entity":256,"action":"on","after":604800}]})").ok);  // the upper bound itself
  for (int i = 0; i < 3; ++i) REQUIRE(h.auto_add(R"({"then":[{"entity":256,"action":"on","after":10}]})").ok);
  CHECK(h.auto_add(R"({"then":[{"entity":256,"action":"on","after":10}]})").err == Err::TableFull);
}

TEST_CASE("encode_res_ok_index carries the new index") {
  char buf[96];
  JsonWriter w(buf, sizeof(buf));
  encode_res_ok_index(w, 8, 3);
  CHECK(std::string(w.c_str()) == R"({"type":"res","id":8,"ok":true,"result":{"index":3}})");
}

TEST_CASE("pair opens the Zigbee network for 1..254 seconds, 180 by default") {
  Home h;
  auto pair = [&](const std::string& a) {
    const std::string frame = R"({"type":"req","id":1,"op":"pair","args":)" + a + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    return pair_meta(r, m.args, 1);
  };
  auto m = pair("{}");
  CHECK(m.out.ok);
  CHECK(m.chip == 1);
  CHECK(m.attr == kMetaPair);
  CHECK(m.arg == 180);
  m = pair(R"({"seconds":60})");
  CHECK((m.out.ok && m.arg == 60));
  CHECK(pair(R"({"seconds":1})").arg == 1);
  CHECK(pair(R"({"seconds":254})").arg == 254);
  for (const char* bad : {R"({"seconds":0})", R"({"seconds":255})", R"({"seconds":-3})", R"({"seconds":2.5})",
                          R"({"seconds":"60"})", R"({"seconds":true})", R"({"seconds":null})"}) {
    CAPTURE(bad);
    const auto o = pair(bad);
    CHECK_FALSE(o.out.ok);
    CHECK(o.out.err == Err::BadArgs);
  }
  // No args object at all is also "default".
  Reader r;
  const std::string frame = R"({"type":"req","id":1,"op":"pair"})";
  const ClientMsg msg = decode_client(r, frame.data(), frame.size());
  REQUIRE(msg.kind == ClientMsg::Kind::Req);
  CHECK(pair_meta(r, msg.args, 1).arg == 180);
}

TEST_CASE("unpair and identify target a Zigbee device only") {
  Home h;
  declare(h.reg, 2, 0x0200, hubproto::DeviceType::Switch, {{0x01, ValueType::Bool, 0x07}});  // a Matter-side mirror
  auto meta = [&](const std::string& a, std::uint8_t attr) {
    const std::string frame = R"({"type":"req","id":1,"op":"x","args":)" + a + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    return device_meta(h.reg, r, m.args, attr, 1);
  };
  auto u = meta(R"({"entity":256})", kMetaUnpair);
  CHECK(u.out.ok);
  CHECK((u.chip == 1 && u.attr == kMetaUnpair && u.arg == 0x0100));
  auto i = meta(R"({"entity":257})", kMetaIdentify);
  CHECK((i.out.ok && i.attr == kMetaIdentify && i.arg == 0x0101));
  CHECK(meta(R"({"entity":4660})", kMetaUnpair).out.err == Err::NotFound);   // unknown
  CHECK(meta(R"({"entity":1})", kMetaIdentify).out.err == Err::NotFound);    // a chip is not a device
  CHECK(meta(R"({"entity":512})", kMetaUnpair).out.err == Err::BadArgs);     // lives on the Matter chip
  for (const char* bad : {"{}", R"({"entity":-1})", R"({"entity":65536})", R"({"entity":"256"})", R"({"entity":1.5})"}) {
    CAPTURE(bad);
    const auto o = meta(bad, kMetaUnpair);
    CHECK_FALSE(o.out.ok);
    CHECK(o.out.err == Err::BadArgs);
  }
  // No args object at all.
  Reader r;
  const std::string frame = R"({"type":"req","id":1,"op":"unpair"})";
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  CHECK(device_meta(h.reg, r, m.args, kMetaUnpair, 1).out.err == Err::BadArgs);
}

TEST_CASE("identify and unpair also work for a Matter device (the commissioner does it)") {
  Home h;
  declare(h.reg, 2, 0x0200, hubproto::DeviceType::Switch, {{0x01, ValueType::Bool, 0x07}});  // the Matter mirror
  declare(h.reg, 3, 0x0300, hubproto::DeviceType::Sensor, {{0x10, ValueType::I16, 0x05}});  // a Matter device
  auto meta = [&](const std::string& a, std::uint8_t attr) {
    const std::string frame = R"({"type":"req","id":1,"op":"x","args":)" + a + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    // The Matter chip (0x03) is known to the hub.
    return device_meta(h.reg, r, m.args, attr, 1, 3);
  };
  // A Matter device: the Identify command goes to the Matter commissioner.
  auto i = meta(R"({"entity":768})", kMetaIdentify);
  CHECK(i.out.ok);
  CHECK((i.chip == 3 && i.attr == kMetaIdentify && i.arg == 0x0300));
  // And it can be taken out of the fabric by the same commissioner.
  auto u = meta(R"({"entity":768})", kMetaUnpair);
  CHECK(u.out.ok);
  CHECK((u.chip == 3 && u.attr == kMetaUnpair && u.arg == 0x0300));
  // Without the Matter chip both are refused.
  Reader r;
  const std::string frame = R"({"type":"req","id":1,"op":"identify","args":{"entity":768}})";
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  CHECK(device_meta(h.reg, r, m.args, kMetaIdentify, 1).out.err == Err::BadArgs);
  CHECK(device_meta(h.reg, r, m.args, kMetaUnpair, 1).out.err == Err::BadArgs);
}

TEST_CASE("device.ota takes a Zigbee device, an http url and a sha256") {
  Home h;
  declare(h.reg, 2, 0x0200, hubproto::DeviceType::Switch, {{0x01, ValueType::Bool, 0x07}});  // a Matter mirror
  const std::string sha(64, 'a');
  auto ota = [&](const std::string& a) {
    const std::string frame = R"({"type":"req","id":1,"op":"device.ota","args":)" + a + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    return device_ota_meta(h.reg, r, m.args, 1);
  };
  auto args = [&](std::uint16_t entity, const std::string& url, const std::string& digest) {
    return R"({"entity":)" + std::to_string(entity) + R"(,"url":")" + url + R"(","sha256":")" +
           digest + R"("})";
  };

  const auto d = ota(args(0x0100, "https://example.org/fw.ota", sha));
  CHECK(d.out.ok);
  CHECK(d.entity == 0x0100);
  CHECK(std::string(d.url) == "https://example.org/fw.ota");
  CHECK(std::string(d.sha256) == sha);

  CHECK(ota(args(0x0100, "http://example.org/fw.ota", sha)).out.ok);   // http is fine
  CHECK(ota(args(0x0200, "https://example.org/fw.ota", sha)).out.err == Err::BadArgs);  // Matter side
  CHECK(ota(args(0x0999, "https://example.org/fw.ota", sha)).out.err == Err::NotFound);  // unknown
  CHECK(ota(args(0x0001, "https://example.org/fw.ota", sha)).out.err == Err::NotFound);  // a chip
  CHECK(ota(args(0x0100, "ftp://example.org/fw.ota", sha)).out.err == Err::BadArgs);      // not http(s)
  CHECK(ota(args(0x0100, "example.org/fw.ota", sha)).out.err == Err::BadArgs);           // no scheme
  CHECK(ota(args(0x0100, "https://example.org/fw.ota", "abc")).out.err == Err::BadArgs); // short digest
  CHECK(ota(args(0x0100, "https://example.org/fw.ota", std::string(64, 'z'))).out.err == Err::BadArgs);
  CHECK(ota(args(0x0100, "https://example.org/fw.ota", std::string(63, 'a') + "!")).out.err == Err::BadArgs);
  // No args at all.
  Reader r;
  const std::string frame = R"({"type":"req","id":1,"op":"device.ota"})";
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  CHECK(device_ota_meta(h.reg, r, m.args, 1).out.err == Err::BadArgs);
}

// ---- scenes ----------------------------------------------------------------------------
namespace {
const char* kEvening = R"({"name":"evening","actions":[)"
                       R"({"entity":257,"attr":1,"value":true},{"entity":257,"attr":2,"value":100},)"
                       R"({"entity":256,"attr":1,"value":false}]})";
}

TEST_CASE("scene.put stores a scene, scene.apply sends every action, scene.del removes it") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  const auto* s = h.scenes.find("evening");
  REQUIRE(s != nullptr);
  CHECK(s->count == 3);
  CHECK(s->actions[1].value.type == ValueType::U8);

  const auto o = h.scene_apply(R"({"name":"evening"})");
  CHECK(o.ok);
  CHECK(o.has_counts);
  CHECK(o.sent == 3);
  CHECK(o.skipped == 0);
  CHECK(h.sent == std::vector<std::string>{"257:1", "257:2", "256:1"});

  CHECK(h.scene_del(R"({"name":"evening"})").ok);
  CHECK(h.scene_del(R"({"name":"evening"})").err == Err::NotFound);
  CHECK(h.scene_apply(R"({"name":"evening"})").err == Err::NotFound);
}

TEST_CASE("scene.put replaces by name and rejects bad input with specific codes") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  CHECK(h.scene_put(R"({"name":"evening","actions":[{"entity":256,"attr":1,"value":true}]})").ok);
  CHECK(h.scenes.find("evening")->count == 1);
  CHECK(h.scenes.active_count() == 1);

  struct Case { const char* args; Err err; };
  const Case bad[] = {
      {R"({"actions":[{"entity":256,"attr":1,"value":true}]})", Err::BadArgs},                  // no name
      {R"({"name":"Evening","actions":[{"entity":256,"attr":1,"value":true}]})", Err::BadArgs},  // bad name
      {R"({"name":"x"})", Err::BadArgs},                                                          // no actions
      {R"({"name":"x","actions":[]})", Err::BadArgs},
      {R"({"name":"x","actions":{"entity":256}})", Err::BadArgs},
      {R"({"name":"x","actions":[{"entity":256,"attr":1,"value":true},{"entity":256,"attr":1,"value":false}]})", Err::BadArgs},  // twice
      {R"({"name":"x","actions":[{"entity":256,"attr":1,"value":5}]})", Err::BadArgs},          // wrong type
      {R"({"name":"x","actions":[{"entity":257,"attr":2,"value":300}]})", Err::BadArgs},        // out of range
      {R"({"name":"x","actions":[{"entity":256,"attr":19,"value":1}]})", Err::ReadOnly},        // power is read-only
      {R"({"name":"x","actions":[{"entity":259,"attr":1,"value":true}]})", Err::ReadOnly},      // read-only on/off
      {R"({"name":"x","actions":[{"entity":4660,"attr":1,"value":true}]})", Err::NotFound},
      {R"({"name":"x","actions":[{"entity":1,"attr":113,"value":1}]})", Err::NotFound},         // a chip is not a device
      {R"({"name":"x","actions":[{"entity":256,"attr":99,"value":true}]})", Err::NotFound},
      {R"({"name":"x","actions":[{"entity":256,"attr":1,"value":true},{"entity":257,"attr":1,"value":true},{"entity":257,"attr":2,"value":1},{"entity":258,"attr":80,"value":true},{"entity":256,"attr":19,"value":1}]})", Err::BadArgs},  // too many (5 > 4)
  };
  for (const auto& c : bad) {
    CAPTURE(c.args);
    const auto o = h.scene_put(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.scenes.find("x") == nullptr);        // nothing half-stored
  CHECK(h.scenes.find("evening")->count == 1); // and the existing one is untouched

  const char* one = R"("actions":[{"entity":256,"attr":1,"value":true}]})";
  REQUIRE(h.scene_put(std::string(R"({"name":"a",)") + one).ok);
  REQUIRE(h.scene_put(std::string(R"({"name":"b",)") + one).ok);
  CHECK(h.scene_put(std::string(R"({"name":"c",)") + one).err == Err::TableFull);
}

TEST_CASE("scene.apply skips actions whose target went away, and counts what the dispatcher refused") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  h.reg.clear_chip(1);  // every device on chip 1 vanishes
  auto o = h.scene_apply(R"({"name":"evening"})");
  CHECK(o.ok);
  CHECK(o.sent == 0);
  CHECK(o.skipped == 3);
  CHECK(h.sent.empty());

  Home g;
  REQUIRE(g.scene_put(kEvening).ok);
  o = g.scene_apply(R"({"name":"evening"})", /*accept=*/false);  // the dispatcher queue is full
  CHECK(o.ok);
  CHECK(o.sent == 0);
  CHECK(o.skipped == 3);
  CHECK(g.sent.size() == 3);  // each was offered
}

TEST_CASE("scene.apply refuses a missing or malformed name") {
  Home h;
  CHECK(h.scene_apply("{}").err == Err::BadArgs);
  CHECK(h.scene_apply(R"({"name":5})").err == Err::BadArgs);
  CHECK(h.scene_apply(R"({"name":"nope"})").err == Err::NotFound);
}

TEST_CASE("write_scene and encode_res_ok_counts") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  char buf[512];
  JsonWriter w(buf, sizeof(buf));
  core::app::write_scene(w, *h.scenes.find("evening"));
  CHECK(std::string(w.c_str()) ==
        R"({"name":"evening","actions":[{"entity":257,"attr":1,"value":true},)"
        R"({"entity":257,"attr":2,"value":100},{"entity":256,"attr":1,"value":false}]})");
  JsonWriter r(buf, sizeof(buf));
  core::app::encode_res_ok_counts(r, 4, 2, 1);
  CHECK(std::string(r.c_str()) == R"({"type":"res","id":4,"ok":true,"result":{"sent":2,"skipped":1}})");
}

// ---- schedules, timers and rules that apply a scene ------------------------------------

TEST_CASE("a schedule or timer can apply a scene instead of switching one device") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  const std::uint8_t id = h.scenes.find("evening")->id;

  auto o = h.auto_add(R"({"time":"22:00","days":"weekdays","then":[{"scene":"evening"}]})");
  REQUIRE(o.ok);
  const auto* s = h.sched.find_by_id(static_cast<std::uint8_t>(o.index));
  REQUIRE(s != nullptr);
  CHECK(s->actions.first().entity == core::kSceneTarget);
  CHECK(s->actions.first().attr == id);
  CHECK(s->minute_of_day == 22 * 60);

  o = h.auto_add(R"({"then":[{"scene":"evening","after":60}]})");
  REQUIRE(o.ok);
  const auto* t = h.timers.get(0);
  REQUIRE(t != nullptr);
  CHECK(t->action.entity == core::kSceneTarget);
  CHECK(t->action.attr == id);
}

TEST_CASE("a scene target is refused when ambiguous, unknown or malformed") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  struct Case { const char* args; Err err; };
  const Case bad[] = {
      {R"({"time":"22:00","scene":"evening","entity":256})", Err::BadArgs},
      {R"({"time":"22:00","scene":"evening","action":"on"})", Err::BadArgs},
      {R"({"time":"22:00","then":[{"scene":"nope"}]})", Err::NotFound},
      {R"({"time":"22:00","scene":"Bad Name"})", Err::BadArgs},
      {R"({"time":"22:00","scene":5})", Err::BadArgs},
      {R"({"time":"22:00"})", Err::BadArgs},  // neither
  };
  for (const auto& c : bad) {
    CAPTURE(c.args);
    const auto o = h.auto_add(c.args);
    CHECK_FALSE(o.ok);
    CHECK(o.err == c.err);
  }
  CHECK(h.sched.active_count() == 0);
  CHECK(h.auto_add(R"({"then":[{"scene":"nope","after":5}]})").err == Err::NotFound);
  CHECK(h.timers.active_count() == 0);
}

TEST_CASE("a rule can apply a scene") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  const std::uint8_t id = h.scenes.find("evening")->id;
  const auto o = h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"==","value":true},"then":[{"scene":"evening"}],"cooldown_s":30})");
  REQUIRE(o.ok);
  const auto* r = h.rules.find_by_id(static_cast<std::uint8_t>(o.index));
  REQUIRE(r != nullptr);
  CHECK(r->actions.first().entity == core::kSceneTarget);
  CHECK(r->actions.first().attr == id);

  for (const char* bad : {R"({"when":{"entity":258,"attr":80,"op":"any"},"then":[{"scene":"nope"}]})",
                          R"({"when":{"entity":258,"attr":80,"op":"any"},"then":[{"scene":"evening","entity":257}]})",
                          R"({"when":{"entity":258,"attr":80,"op":"any"},"then":[{"scene":"evening","value":true}]})"}) {
    CAPTURE(bad);
    CHECK_FALSE(h.auto_add(bad).ok);
  }
  CHECK(h.rules.rule_count() == 1);
}

TEST_CASE("a scene that something uses cannot be deleted") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  h.busy_ids.insert(h.scenes.find("evening")->id);
  const auto o = h.scene_del(R"({"name":"evening"})");
  CHECK_FALSE(o.ok);
  CHECK(o.err == Err::BadArgs);
  CHECK(h.scenes.find("evening") != nullptr);
  h.busy_ids.clear();
  CHECK(h.scene_del(R"({"name":"evening"})").ok);
}

TEST_CASE("an automation that applies a scene is written with the scene's name") {
  Home h;
  REQUIRE(h.scene_put(kEvening).ok);
  const std::uint8_t sid = h.scenes.find("evening")->id;
  char buf[512];
  core::app::ActionView act{};
  act.entity = core::kSceneTarget;
  act.attr = sid;
  act.value = Value::make_bool(true);
  act.scene = "evening";
  core::app::AutomationView v;
  v.id = 1;
  v.kind = "schedule";
  v.actions = &act;
  v.action_count = 1;
  v.has_time = true;
  v.minute_of_day = 22 * 60;
  JsonWriter w(buf, sizeof(buf));
  core::app::write_automation(w, v);
  CHECK(std::string(w.c_str()).find(R"("then":[{"scene":"evening"}])") != std::string::npos);

  act.scene = nullptr;  // the scene is gone: the step is still visible
  JsonWriter gone(buf, sizeof(buf));
  core::app::write_automation(gone, v);
  CHECK(std::string(gone.c_str()).find(R"("then":[{"scene":"?"}])") != std::string::npos);
}

// ---- sun-relative times ---------------------------------------------------------------------

TEST_CASE("a schedule accepts sunrise/sunset times with an offset, and writes them back the same way") {
  Home h;
  for (const char* t : {"sunset", "sunset+30", "sunrise-15", "sunrise+180"}) {
    CAPTURE(t);
    const auto o = h.auto_add(std::string(R"({"time":")") + t + R"(","days":"daily","then":[{"entity":256,"action":"on"}]})");
    REQUIRE(o.ok);
    char buf[160];
    JsonWriter w(buf, sizeof(buf));
    core::app::AutomationView v;
    v.kind = "schedule";
    v.has_time = true;
    v.minute_of_day = h.sched.find_by_id(static_cast<std::uint8_t>(o.index))->minute_of_day;
    core::app::write_automation(w, v);
    CHECK(std::string(w.c_str()).find(std::string(R"("time":")") + t + "\"") != std::string::npos);
    CHECK(h.auto_del(std::string(R"({"id":)") + std::to_string(o.index) + "}").ok);
  }
  for (const char* bad : {"sunset+181", "sunrise-181", "sunset+", "Sunset", "noon", "25:00", "sunset 30"}) {
    CAPTURE(bad);
    const auto o = h.auto_add(std::string(R"({"time":")") + bad + R"(","then":[{"entity":256,"action":"on"}]})");
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
  CHECK(h.sched.active_count() == 0);
}

TEST_CASE("a rule window can start or end at the sun") {
  Home h;
  const std::string base = R"({"when":{"entity":258,"attr":80,"op":"any"},"then":[{"entity":257,"attr":1,"value":true}],"between":)";
  auto o = h.auto_add(base + R"({"from":"sunset","to":"23:00"}})");
  REQUIRE(o.ok);
  const auto* r = h.rules.find_by_id(static_cast<std::uint8_t>(o.index));
  CHECK(r->window_start == core::solar_point(true, 0));
  CHECK(r->window_end == 23 * 60);
  char buf[512];
  JsonWriter w(buf, sizeof(buf));
  core::app::AutomationView v;
  v.window_start = r->window_start;
  v.window_end = r->window_end;
  core::app::write_automation(w, v);
  CHECK(std::string(w.c_str()).find(R"("between":{"from":"sunset","to":"23:00"})") != std::string::npos);

  CHECK(h.auto_add(base + R"({"from":"sunset+30","to":"sunrise-15"}})").ok);
  for (const char* bad : {R"({"from":"sunset","to":"sunset"}})", R"({"from":"sunset+999","to":"23:00"}})",
                          R"({"from":"dusk","to":"23:00"}})", R"({"from":"sunset"}})"}) {
    CAPTURE(bad);
    CHECK_FALSE(h.auto_add(base + bad).ok);
  }
  CHECK(h.rules.rule_count() == 2);
}

TEST_CASE("location.set takes numeric lat/lon in range and nothing else") {
  auto parse = [](const std::string& args, double& lat, double& lon) {
    const std::string frame = R"({"type":"req","id":1,"op":"location.set","args":)" + args + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    return core::app::location_parse(r, m.args, lat, lon);
  };
  double lat = 0, lon = 0;
  CHECK(parse(R"({"lat":50.08,"lon":14.43})", lat, lon).ok);
  CHECK(lat == doctest::Approx(50.08));
  CHECK(lon == doctest::Approx(14.43));
  CHECK(parse(R"({"lat":-90,"lon":180})", lat, lon).ok);   // the limits themselves
  CHECK(parse(R"({"lat":90,"lon":-180})", lat, lon).ok);
  for (const char* bad : {R"({})", R"({"lat":50})", R"({"lon":14})", R"({"lat":"50","lon":14})", R"({"lat":null,"lon":14})",
                          R"({"lat":90.1,"lon":0})", R"({"lat":-91,"lon":0})", R"({"lat":0,"lon":180.5})", R"({"lat":0,"lon":-181})",
                          R"({"lat":true,"lon":1})", R"({"lat":1e999,"lon":1})"}) {
    CAPTURE(bad);
    const auto o = parse(bad, lat, lon);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
}

TEST_CASE("presence.report takes a name and a boolean and refuses anything else") {
  auto parse = [](const std::string& args, char* name, std::size_t cap, bool& home) {
    const std::string frame = R"({"type":"req","id":1,"op":"presence.report","args":)" + args + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    return core::app::presence_report_parse(r, m.args, name, cap, home);
  };
  char name[24] = {0};
  bool home = false;
  CHECK(parse(R"({"name":"Anna phone","home":true})", name, sizeof(name), home).ok);
  CHECK(std::string(name) == "Anna phone");
  CHECK(home);
  CHECK(parse(R"({"name":"Anna phone","home":false})", name, sizeof(name), home).ok);
  CHECK_FALSE(home);
  for (const char* bad : {R"({})", R"({"name":"Anna"})", R"({"home":true})", R"({"name":"","home":true})",
                          R"({"name":"Anna","home":"yes"})", R"({"name":"Anna","home":2})",
                          R"({"name":"Anna","home":null})", R"({"name":42,"home":true})"}) {
    CAPTURE(bad);
    const auto o = parse(bad, name, sizeof(name), home);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
}

TEST_CASE("presence.remove takes an entity id") {
  auto parse = [](const std::string& args, std::int64_t& entity) {
    const std::string frame = R"({"type":"req","id":1,"op":"presence.remove","args":)" + args + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    return core::app::presence_remove_parse(r, m.args, entity);
  };
  std::int64_t entity = 0;
  CHECK(parse(R"({"entity":3968})", entity).ok);
  CHECK(entity == 3968);
  for (const char* bad : {R"({})", R"({"entity":-1})", R"({"entity":70000})", R"({"entity":"x"})"}) {
    CAPTURE(bad);
    const auto o = parse(bad, entity);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
}

TEST_CASE("wifi.set needs a valid SSID and password and refuses anything else with a reason") {
  auto parse = [](const std::string& args, std::string& ssid_out, std::string& pass_out) {
    const std::string frame = R"({"type":"req","id":1,"op":"wifi.set","args":)" + args + "}";
    Reader r;
    const ClientMsg m = decode_client(r, frame.data(), frame.size());
    REQUIRE(m.kind == ClientMsg::Kind::Req);
    char ssid[64] = {}, pass[96] = {};
    const auto o = core::app::wifi_parse(r, m.args, ssid, sizeof(ssid), pass, sizeof(pass));
    ssid_out = ssid;
    pass_out = pass;
    return o;
  };
  std::string s, p;
  CHECK(parse(R"({"ssid":"home","password":"correct horse"})", s, p).ok);
  CHECK(s == "home");
  CHECK(p == "correct horse");
  CHECK(parse(R"({"ssid":"cafe","password":""})", s, p).ok);  // open network
  CHECK(parse(R"({"ssid":"Тест","password":"12345678"})", s, p).ok);
  for (const char* bad : {R"({})", R"({"ssid":"home"})", R"({"password":"12345678"})", R"({"ssid":"","password":"12345678"})",
                          R"({"ssid":"home","password":"short"})", R"({"ssid":5,"password":"12345678"})",
                          R"({"ssid":"home","password":null})", R"({"ssid":"a\nb","password":"12345678"})",
                          R"({"ssid":"home","password":"123456789012345678901234567890123456789012345678901234567890123456"})"}) {
    CAPTURE(bad);
    const auto o = parse(bad, s, p);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
}

// ---- firmware update (OTA) -------------------------------------------------------------------

namespace {

// {"chip":1,"url":"…","sha256":"…"} with the parts the test wants.
std::string ota_args(int chip, const std::string& url, const std::string& sha) {
  return "{\"chip\":" + std::to_string(chip) + ",\"url\":\"" + url + "\",\"sha256\":\"" + sha + "\"}";
}

Outcome ota_parse(const std::string& args, core::app::OtaRequest& req) {
  const std::string frame = R"({"type":"req","id":1,"op":"ota.start","args":)" + args + "}";
  Reader r;
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  return core::app::ota_start_parse(r, m.args, req);
}

}  // namespace

TEST_CASE("ota.start takes a chip, an http(s) url and a 64-hex digest") {
  const std::string sha(64, 'a');
  core::app::OtaRequest req;
  REQUIRE(ota_parse(ota_args(1, "https://example.com/fw.bin", sha), req).ok);
  CHECK(req.chip == core::app::kOtaChipZigbee);
  CHECK(std::string(req.url) == "https://example.com/fw.bin");
  CHECK(std::string(req.sha256) == sha);

  REQUIRE(ota_parse(ota_args(2, "http://example.com/fw.bin", sha), req).ok);
  CHECK(req.chip == core::app::kOtaChipThread);

  // upper case hex is hex too
  REQUIRE(ota_parse(ota_args(2, "http://example.com/fw.bin", std::string(64, 'F')), req).ok);
  CHECK(std::string(req.sha256) == std::string(64, 'F'));
}

TEST_CASE("ota.start refuses a chip it does not know, a bad url and a bad digest") {
  const std::string sha(64, 'a');
  core::app::OtaRequest req;
  const std::vector<std::string> bad = {
      ota_args(0, "https://example.com/fw.bin", sha),
      ota_args(3, "https://example.com/fw.bin", sha),
      ota_args(-1, "https://example.com/fw.bin", sha),
      ota_args(257, "https://example.com/fw.bin", sha),  // 257 & 0xff == 1: must not slip through
      R"({"chip":"1","url":"https://example.com/fw.bin","sha256":")" + sha + R"("})",
      R"({"url":"https://example.com/fw.bin","sha256":")" + sha + R"("})",
      ota_args(1, "ftp://example.com/fw.bin", sha),
      ota_args(1, "example.com/fw.bin", sha),
      ota_args(1, "", sha),
      ota_args(1, "HTTPS://example.com/fw.bin", sha),  // the scheme is case sensitive
      R"({"chip":1,"sha256":")" + sha + R"("})",
      ota_args(1, "https://example.com/fw.bin", std::string(63, 'a')),
      ota_args(1, "https://example.com/fw.bin", std::string(65, 'a')),
      ota_args(1, "https://example.com/fw.bin", std::string(63, 'a') + "g"),
      ota_args(1, "https://example.com/fw.bin", ""),
      R"({"chip":1,"url":"https://example.com/fw.bin"})",
  };
  for (const auto& args : bad) {
    CAPTURE(args);
    const auto o = ota_parse(args, req);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
}

// ---- access: the app token and the relay ---------------------------------------------------------

namespace {

Outcome token_parse(const std::string& args, std::string& out) {
  const std::string frame = R"({"type":"req","id":1,"op":"access.token.set","args":)" + args + "}";
  Reader r;
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  char tok[core::app::kMaxToken + 1] = {};
  const auto o = core::app::access_token_parse(r, m.args, tok, sizeof(tok));
  out = tok;
  return o;
}

Outcome relay_parse(const std::string& args, core::app::RelayRequest& req) {
  const std::string frame = R"({"type":"req","id":1,"op":"access.relay.set","args":)" + args + "}";
  Reader r;
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  return core::app::access_relay_parse(r, m.args, req);
}

}  // namespace

TEST_CASE("access.token.set takes the same token the console takes") {
  std::string t;
  REQUIRE(token_parse(R"({"token":"12345678"})", t).ok);
  CHECK(t == "12345678");
  REQUIRE(token_parse(R"({"token":")" + std::string(64, 'x') + R"("})", t).ok);  // exactly the limit
  CHECK(t.size() == 64);

  const std::vector<std::string> bad = {
      R"({"token":"1234567"})",                       // too short
      R"({"token":")" + std::string(65, 'x') + R"("})",  // too long
      R"({"token":"1234 678"})",                      // a space inside
      R"({"token":"12345678 "})",                     // a space at the end
      R"({"token":"1234567\n"})",                     // not printable
      R"({"token":""})",
      R"({"token":12345678})",
      R"({})",
  };
  for (const auto& args : bad) {
    CAPTURE(args);
    const auto o = token_parse(args, t);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
}

TEST_CASE("access.relay.set takes a relay url and a secret") {
  core::app::RelayRequest req;
  REQUIRE(relay_parse(R"({"url":"wss://relay.example.com:9090/tunnel/my-hub","secret":"s3cret"})", req).ok);
  CHECK(std::string(req.url) == "wss://relay.example.com:9090/tunnel/my-hub");
  CHECK(std::string(req.secret) == "s3cret");
  REQUIRE(relay_parse(R"({"url":"https://relay.example.com/","secret":"s3cret"})", req).ok);

  const std::vector<std::string> bad = {
      R"({"url":"","secret":"s3cret"})",
      R"({"url":"relay.example.com","secret":"s3cret"})",
      R"({"url":"ftp://relay.example.com","secret":"s3cret"})",
      R"({"url":"wss://relay.example.com","secret":123})",
      R"({"secret":"s3cret"})",
      R"({})",
  };
  for (const auto& args : bad) {
    CAPTURE(args);
    const auto o = relay_parse(args, req);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
}

TEST_CASE("access.relay.set may leave the secret out") {
  // A hub that was flashed with a secret of its own uses the one in its firmware:
  // the person who receives the box never types a secret.
  core::app::RelayRequest req;
  REQUIRE(relay_parse(R"({"url":"wss://relay.example.com/tunnel/my-hub"})", req).ok);
  CHECK(std::string(req.url) == "wss://relay.example.com/tunnel/my-hub");
  CHECK(std::string(req.secret).empty());
  REQUIRE(relay_parse(R"({"url":"wss://relay.example.com/tunnel/my-hub","secret":""})", req).ok);
  CHECK(std::string(req.secret).empty());
}

// ---- Matter commissioning --------------------------------------------------------------

namespace {
auto matter_parse(const std::string& args) {
  const std::string frame = R"({"type":"req","id":1,"op":"matter.commission","args":)" + args + "}";
  Reader r;
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  return matter_commission_parse(r, m.args);
}

auto share_parse(const std::string& args) {
  const std::string frame = R"({"type":"req","id":1,"op":"matter.share","args":)" + args + "}";
  Reader r;
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  return matter_share_parse(r, m.args);
}
}  // namespace

TEST_CASE("matter.share asks for a window of a sane length") {
  // The length is optional; the default is five minutes.
  auto d = share_parse(R"({})");
  REQUIRE(d.out.ok);
  CHECK(d.seconds == 300);

  auto s = share_parse(R"({"seconds":60})");
  REQUIRE(s.out.ok);
  CHECK(s.seconds == 60);

  // A window longer than a quarter of an hour, or shorter than a second, is
  // not a window.
  CHECK(share_parse(R"({"seconds":0})").out.err == Err::BadArgs);
  CHECK(share_parse(R"({"seconds":901})").out.err == Err::BadArgs);
}

TEST_CASE("matter.commission takes the bytes the phone read, with the kind that says what they are") {
  // The enhanced advertisement of a device: opcode, version, vendor, product, discriminator, hash.
  auto m = matter_parse(R"({"kind":1,"payload":"0001f1ff0080000fa1b2c3d4"})");
  REQUIRE(m.out.ok);
  CHECK(m.kind == hubproto::kMatterKindManufacturer);
  CHECK(m.len == 12);
  CHECK(m.bytes[0] == 0x00);
  CHECK(m.bytes[1] == 0x01);
  CHECK(m.bytes[11] == 0xd4);

  // The commissioning service data: seven bytes.
  auto s = matter_parse(R"({"kind":0,"payload":"01000fa1b2c3d4"})");
  REQUIRE(s.out.ok);
  CHECK(s.kind == hubproto::kMatterKindService);
  CHECK(s.len == 7);
  CHECK(s.bytes[0] == 0x01);   // the version
  CHECK(s.bytes[1] == 0x00);   // the discriminator, little-endian
  CHECK(s.bytes[2] == 0x0f);
  CHECK(s.bytes[6] == 0xd4);   // the last byte of the setup hash

  // The payload of a QR code: eleven bytes.
  auto q = matter_parse(R"({"kind":2,"payload":"88ff07004400e04b846802"})");
  REQUIRE(q.out.ok);
  CHECK(q.kind == hubproto::kMatterKindQr);
  CHECK(q.len == 11);

  // Upper case hex is the same bytes.
  auto u = matter_parse(R"({"kind":1,"payload":"0001F1FF0080000FA1B2C3D4"})");
  REQUIRE(u.out.ok);
  CHECK(u.bytes[2] == 0xf1);
}

TEST_CASE("matter.commission refuses bytes that are not what they claim to be") {
  const std::vector<std::string> bad = {
      R"({"kind":3,"payload":"0001f1ff0080000fa1b2c3d4"})",  // no such kind
      R"({"kind":-1,"payload":"0001f1ff0080000fa1b2c3d4"})",
      R"({"kind":"1","payload":"0001f1ff0080000fa1b2c3d4"})",
      R"({"payload":"0001f1ff0080000fa1b2c3d4"})",           // no kind at all
      R"({"kind":1})",                                       // no payload
      R"({"kind":1,"payload":""})",
      R"({"kind":1,"payload":"abc"})",                       // an odd number of digits
      R"({"kind":1,"payload":"0001f1ff0080000fa1b2c3zz"})",  // not hex
      R"({"kind":1,"payload":123})",
      R"({"kind":0,"payload":"0001f1ff0080000fa1b2c3d4"})",  // the service data is 7 bytes
      R"({"kind":0,"payload":"0100"})",
      R"({"kind":1,"payload":"01000fa1b2c3d4"})",            // too short for an onboarding payload
      R"({"kind":2,"payload":"01000fa1b2c3d4"})",
  };
  for (const auto& args : bad) {
    CAPTURE(args);
    const auto o = matter_parse(args);
    CHECK_FALSE(o.out.ok);
    CHECK(o.out.err == Err::BadArgs);
  }

  // No args object at all.
  Reader r;
  const std::string frame = R"({"type":"req","id":1,"op":"matter.commission"})";
  const ClientMsg msg = decode_client(r, frame.data(), frame.size());
  REQUIRE(msg.kind == ClientMsg::Kind::Req);
  CHECK(matter_commission_parse(r, msg.args).out.err == Err::BadArgs);
}

// ---- buttons -------------------------------------------------------------------------
//
// 0x0104 is the remote, 0x0100 a metered plug (on/off, no brightness), 0x0101 a lamp
// (on/off + brightness), 0x0103 a switch whose on/off is read-only.

TEST_CASE("button.set stores a function") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  const auto o = h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})");
  REQUIRE(o.ok);
  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);
  const auto& g = b->gestures[static_cast<std::size_t>(core::Gesture::On)];
  CHECK(g.op == core::Op::Toggle);
  CHECK(g.entity == 0x0101);
}

TEST_CASE("button.set stores on and off as a value on the switch") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  h.heard(hubproto::attr::ButtonEvent::Off);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"set","target":257,"value":true})").ok);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"off","op":"set","target":257,"value":false})").ok);
  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);
  const auto& on = b->gestures[static_cast<std::size_t>(core::Gesture::On)];
  CHECK(on.op == core::Op::Set);
  CHECK(on.attr == 0x01);
  CHECK(on.value == Value::make_bool(true));
  CHECK(b->gestures[static_cast<std::size_t>(core::Gesture::Off)].value == Value::make_bool(false));
}

TEST_CASE("button.set stores a scene by name") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  REQUIRE(h.scene_put(kEvening).ok);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"scene","scene":"evening"})").ok);
  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);
  const auto& g = b->gestures[static_cast<std::size_t>(core::Gesture::On)];
  CHECK(g.op == core::Op::Scene);
  CHECK(g.entity == core::kSceneTarget);
  CHECK(g.attr == h.scenes.find("evening")->id);
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"scene","scene":"nosuch"})").err == Err::NotFound);
}

TEST_CASE("button.set refuses an entity that is not a button") {
  Home h;
  CHECK(h.button_set(R"({"entity":257,"gesture":"on","op":"toggle","target":257})").err == Err::BadArgs);
  CHECK(h.button_set(R"({"entity":9999,"gesture":"on","op":"toggle","target":257})").err == Err::NotFound);
  CHECK(h.button_set(R"({"entity":1,"gesture":"on","op":"toggle","target":257})").err == Err::NotFound);
}

TEST_CASE("button.set refuses a gesture the device has never sent") {
  Home h;
  // Nothing heard yet: the hub does not know this remote has a top key.
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})").err == Err::BadArgs);
  h.heard(hubproto::attr::ButtonEvent::On);
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})").ok);
  // A double is counted by the hub, so it needs no sighting.
  CHECK(h.button_set(R"({"entity":260,"gesture":"double","op":"toggle","target":257})").ok);
  CHECK(h.button_set(R"({"entity":260,"gesture":"release","op":"toggle","target":257})").err == Err::BadArgs);
  CHECK(h.button_set(R"({"entity":260,"gesture":"wiggle","op":"toggle","target":257})").err == Err::BadArgs);
}

TEST_CASE("button.set refuses a target that does not exist") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":9999})").err == Err::NotFound);
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":1})").err == Err::NotFound);
}

TEST_CASE("button.set refuses a target that cannot be switched") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  // 0x0103's on/off is read-only.
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":259})").err == Err::BadArgs);
}

TEST_CASE("button.set refuses dim on a target with no brightness") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::Up);
  CHECK(h.button_set(R"({"entity":260,"gesture":"up","op":"dim_up","target":256})").err == Err::BadArgs);
  CHECK(h.button_set(R"({"entity":260,"gesture":"up","op":"dim_up","target":257})").ok);
}

TEST_CASE("button.set refuses a value outside the attribute's range") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"set","target":257,"attr":2,"value":999})").err ==
        Err::BadArgs);
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"set","target":257,"attr":2,"value":40})").ok);
  CHECK(h.button_set(R"({"entity":260,"gesture":"on","op":"set","target":257,"attr":80,"value":1})").err ==
        Err::NotFound);  // the lamp has no occupancy attribute
}

TEST_CASE("button.set refuses a double while the remote is bound") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  REQUIRE(h.button_bind(R"({"entity":260,"target":257})").ok);
  const auto o = h.button_set(R"({"entity":260,"gesture":"double","op":"toggle","target":257})");
  CHECK(o.err == Err::BadArgs);
  CHECK(std::string(o.msg).find("bound") != std::string::npos);
  const auto n = h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})");
  CHECK(n.err == Err::BadArgs);
  CHECK(std::string(n.msg).find("bound") != std::string::npos);
}

TEST_CASE("button.bind accepts and records the target") {
  Home h;
  const auto o = h.button_bind(R"({"entity":260,"target":257})");
  REQUIRE(o.ok);
  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);
  CHECK(b->bound_to == 0x0101);
  CHECK(h.buttons.sole_target(0x0104) == 0x0101);
}

TEST_CASE("button.bind refuses a target with no on/off") {
  Home h;
  CHECK(h.button_bind(R"({"entity":260,"target":258})").err == Err::BadArgs);   // occupancy sensor
  CHECK(h.button_bind(R"({"entity":260,"target":259})").err == Err::BadArgs);   // read-only on/off
  CHECK(h.button_bind(R"({"entity":260,"target":9999})").err == Err::NotFound);
  CHECK(h.button_bind(R"({"entity":257,"target":256})").err == Err::BadArgs);   // not a button
}

TEST_CASE("button.bind refuses while native gestures carry functions") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})").ok);
  const auto o = h.button_bind(R"({"entity":260,"target":257})");
  CHECK(o.err == Err::BadArgs);
  CHECK(h.buttons.find(0x0104)->bound_to == 0);
  REQUIRE(h.button_clear(R"({"entity":260,"gesture":"on"})").ok);
  CHECK(h.button_bind(R"({"entity":260,"target":257})").ok);
}

TEST_CASE("button.clear removes one gesture and leaves the others") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  h.heard(hubproto::attr::ButtonEvent::Off);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})").ok);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"off","op":"toggle","target":256})").ok);
  REQUIRE(h.button_clear(R"({"entity":260,"gesture":"on"})").ok);
  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);
  CHECK(b->gestures[static_cast<std::size_t>(core::Gesture::On)].op == core::Op::None);
  CHECK(b->gestures[static_cast<std::size_t>(core::Gesture::Off)].op == core::Op::Toggle);
  CHECK(h.button_clear(R"({"entity":260,"gesture":"on"})").err == Err::NotFound);  // nothing there now
  CHECK(h.button_clear(R"({"entity":260,"gesture":"wiggle"})").err == Err::BadArgs);
}

TEST_CASE("op none clears a gesture, like button.clear") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})").ok);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"none"})").ok);
  CHECK(h.buttons.find(0x0104)->gestures[static_cast<std::size_t>(core::Gesture::On)].op == core::Op::None);
}

TEST_CASE("button.unbind clears the binding") {
  Home h;
  REQUIRE(h.button_bind(R"({"entity":260,"target":257})").ok);
  REQUIRE(h.button_unbind(R"({"entity":260})").ok);
  CHECK(h.buttons.find(0x0104)->bound_to == 0);
  CHECK(h.button_unbind(R"({"entity":260})").ok);        // unbinding twice is not an error
  CHECK(h.button_unbind(R"({"entity":9999})").err == Err::NotFound);
}

TEST_CASE("a function whose target vanished is reported, not stored") {
  // The device the button drove has been unpaired, so the registry has the remote but not the
  // lamp. The request must be refused rather than stored against an id that means nothing.
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  Registry lonely;  // the remote only
  declare(lonely, 1, 0x0104, hubproto::DeviceType::Button, {{0x60, ValueType::Enum8, 0x05}});
  Reader r;
  const std::string frame =
      R"({"type":"req","id":1,"op":"x","args":{"entity":260,"gesture":"on","op":"toggle","target":257}})";
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  const auto o = core::app::button_set(lonely, h.buttons, h.scenes, h.groups, r, m.args);
  CHECK(o.err == Err::NotFound);
  CHECK(std::string(o.msg) == "no such target");  // the target, not the remote
  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);  // the remote is still known: the hub heard it press
  CHECK(b->gestures[static_cast<std::size_t>(core::Gesture::On)].op == core::Op::None);
}

TEST_CASE("button.set fills the table and says so") {
  Home h;
  core::ButtonMap<1> tiny;
  tiny.note_seen(0x0999, hubproto::attr::ButtonEvent::On);  // a different remote takes the only slot
  Reader r;
  const std::string frame =
      R"({"type":"req","id":1,"op":"x","args":{"entity":260,"gesture":"double","op":"toggle","target":257}})";
  const ClientMsg m = decode_client(r, frame.data(), frame.size());
  REQUIRE(m.kind == ClientMsg::Kind::Req);
  CHECK(core::app::button_set(h.reg, tiny, h.scenes, h.groups, r, m.args).err == Err::TableFull);
}

TEST_CASE("a remote cannot be bound to a device on another chip") {
  // A Zigbee bind reaches only what the Zigbee coordinator owns. Accept a Matter device as
  // the target and the hub records a binding the radio can never make: the remote drives
  // nothing, its own functions are refused (a bound remote has none), and its tile leaves
  // the room — a remote that is dead in every direction, with no sign of why.
  Home h;
  declare(h.reg, 3, 0x0300, hubproto::DeviceType::Switch,
          {{0x01, ValueType::Bool, 0x07}});
  const auto o = h.button_bind(R"({"entity":260,"target":768})");
  CHECK(o.err == Err::BadArgs);
  CHECK(std::string(o.msg).find("chip") != std::string::npos);
  CHECK(h.buttons.find(0x0104) == nullptr);  // nothing was written
  CHECK(h.button_bind(R"({"entity":260,"target":257})").ok);  // its own chip is fine
}

// Counting presses costs latency, so the hub only counts for a remote that has something on
// its double or triple. That left the person no way to ever see a double: the setup screen
// asks them to press, and a press the hub does not count can never read as two. `button.learn`
// is the screen saying "I am watching this remote now".
TEST_CASE("button.learn names the remote to count presses for") {
  Home h;
  const auto o = h.button_learn(R"({"entity":260})");
  CHECK(o.ok);
  CHECK(h.learned == 260);
}

TEST_CASE("button.learn refuses anything that is not a remote") {
  Home h;
  CHECK(h.button_learn(R"({"entity":257})").err == Err::BadArgs);   // a plug
  CHECK(h.button_learn(R"({"entity":9999})").err == Err::NotFound);
  CHECK(h.button_learn(R"({})").err == Err::BadArgs);
}

// ---- groups ----------------------------------------------------------------------------------

TEST_CASE("group.put stores a group and answers with its id") {
  Home h;
  const auto o = h.group_put(R"({"name":"Lamps","visible":true,"room":"Office","members":[256,257]})");
  REQUIRE(o.ok);
  CHECK(h.put_id != 0);
  const auto* g = h.groups.find_by_id(h.put_id);
  REQUIRE(g != nullptr);
  CHECK(g->count == 2);
  CHECK(std::string(g->name) == "Lamps");
  CHECK(std::string(g->room) == "Office");
}

TEST_CASE("group.put refuses a member without a writable on_off") {
  Home h;
  // 0x0102 is an occupancy sensor, 0x0103 a switch whose on/off is read-only.
  CHECK(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,258]})").ok == false);
  const auto ro = h.group_put(R"({"name":"Lamps","visible":true,"members":[256,259]})");
  CHECK_FALSE(ro.ok);
  CHECK(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,9999]})").ok == false);
}

TEST_CASE("group.put remembers what the group is, and keeps it when the request is silent") {
  Home h;
  const auto made = h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257],"icon":"lamp"})");
  REQUIRE(made.ok);
  const std::uint8_t id = h.put_id;
  CHECK(std::string(h.groups.find_by_id(id)->icon) == "lamp");

  // Renaming a group sends the whole group back without the icon: the picture must survive.
  const std::string rename =
      R"({"id":)" + std::to_string(id) + R"(,"name":"Lights","visible":true,"members":[256,257]})";
  REQUIRE(h.group_put(rename).ok);
  CHECK(std::string(h.groups.find_by_id(id)->name) == "Lights");
  CHECK(std::string(h.groups.find_by_id(id)->icon) == "lamp");

  // Saying null is how the person takes it off.
  const std::string clear =
      R"({"id":)" + std::to_string(id) + R"(,"name":"Lights","visible":true,"members":[256,257],"icon":null})";
  REQUIRE(h.group_put(clear).ok);
  CHECK(h.groups.find_by_id(id)->icon[0] == '\0');
}

TEST_CASE("group.put refuses an icon it could not hand back") {
  Home h;
  for (const char* bad : {R"("Lamp")", R"("tea kettle")", R"("washing-machine-x")", R"(7)"}) {
    const std::string a =
        std::string(R"({"name":"Lamps","visible":true,"members":[256,257],"icon":)") + bad + "}";
    const auto o = h.group_put(a);
    CHECK_FALSE(o.ok);
    CHECK(o.err == Err::BadArgs);
  }
  CHECK(h.groups.active_count() == 0);
}

TEST_CASE("group.put refuses the same device twice") {
  Home h;
  CHECK_FALSE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,256]})").ok);
}

TEST_CASE("group.put allows a device that is already in another group") {
  // "all the lights" and "the bedroom lights" are both legitimate (spec 5.1).
  Home h;
  REQUIRE(h.group_put(R"({"name":"All","visible":true,"members":[256,257]})").ok);
  CHECK(h.group_put(R"({"name":"Some","visible":true,"members":[257]})").ok);
}

TEST_CASE("group.put refuses a name that is not a device name") {
  Home h;
  CHECK_FALSE(h.group_put(R"({"name":"0x10","visible":true,"members":[256]})").ok);
  CHECK_FALSE(h.group_put(R"({"name":"  ","visible":true,"members":[256]})").ok);
  CHECK_FALSE(h.group_put(R"({"name":"","visible":true,"members":[256]})").ok);
}

TEST_CASE("group.put allows no name when the group is invisible") {
  Home h;
  const auto o = h.group_put(R"({"visible":false,"members":[256,257]})");
  REQUIRE(o.ok);
  const auto* g = h.groups.find_by_id(h.put_id);
  REQUIRE(g != nullptr);
  CHECK_FALSE(g->visible);
  CHECK(g->name[0] == '\0');
}

TEST_CASE("group.put replaces a group by id and keeps the id") {
  Home h;
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256]})").ok);
  const std::uint8_t id = h.put_id;
  const std::string again =
      R"({"id":)" + std::to_string(id) + R"(,"name":"Lamps","visible":true,"members":[256,257]})";
  REQUIRE(h.group_put(again).ok);
  CHECK(h.groups.active_count() == 1);
  CHECK(h.groups.find_by_id(id)->count == 2);
  // An id that names no group is a mistake, not a request to create one.
  CHECK_FALSE(h.group_put(R"({"id":99,"name":"Ghost","visible":true,"members":[256]})").ok);
}

TEST_CASE("group.del refuses while a remote uses the group") {
  Home h;
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256]})").ok);
  const std::uint8_t id = h.put_id;
  h.heard(hubproto::attr::ButtonEvent::On);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","group":)" + std::to_string(id) + "}").ok);

  const auto o = h.group_del(R"({"id":)" + std::to_string(id) + "}");
  CHECK_FALSE(o.ok);
  CHECK(o.err == Err::BadArgs);
  CHECK(std::string(o.msg).find("remote") != std::string::npos);
  CHECK(h.groups.find_by_id(id) != nullptr);

  // Once the key no longer points at it, it goes.
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"none"})").ok);
  CHECK(h.group_del(R"({"id":)" + std::to_string(id) + "}").ok);
  CHECK(h.groups.find_by_id(id) == nullptr);
}

TEST_CASE("group.del on a group that is not there says so") {
  Home h;
  const auto o = h.group_del(R"({"id":9})");
  CHECK_FALSE(o.ok);
  CHECK(o.err == Err::NotFound);
}

TEST_CASE("group.apply toggles and reports what went out") {
  Home h;
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257]})").ok);
  const std::string id = std::to_string(h.put_id);
  h.known = {{0x0100, true}, {0x0101, false}};

  const auto o = h.group_apply(R"({"id":)" + id + R"(,"op":"toggle"})");
  REQUIRE(o.ok);
  CHECK(o.has_counts);
  CHECK(o.sent == 1);      // only the one that is on has to change
  CHECK(o.skipped == 1);
  REQUIRE(h.sent.size() == 1);
  CHECK(h.sent[0] == "256:1");

  h.sent.clear();
  const auto on = h.group_apply(R"({"id":)" + id + R"(,"op":"on"})");
  REQUIRE(on.ok);
  CHECK(on.sent == 1);     // 256 is already on
  CHECK(h.sent[0] == "257:1");

  CHECK_FALSE(h.group_apply(R"({"id":)" + id + R"(,"op":"sideways"})").ok);
  CHECK(h.group_apply(R"({"id":99,"op":"on"})").err == Err::NotFound);
}

TEST_CASE("group.apply skips a member that is gone") {
  Home h;
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257]})").ok);
  h.accept_group = false;  // the dispatcher takes nothing: both members have gone
  const auto o = h.group_apply(R"({"id":)" + std::to_string(h.put_id) + R"(,"op":"off"})");
  REQUIRE(o.ok);
  CHECK(o.sent == 0);
  CHECK(o.skipped == 2);
}

TEST_CASE("button.set points a key at a group") {
  Home h;
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257]})").ok);
  const std::uint8_t id = h.put_id;
  h.heard(hubproto::attr::ButtonEvent::On);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","group":)" + std::to_string(id) + "}").ok);

  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);
  const auto& g = b->gestures[static_cast<std::size_t>(core::Gesture::On)];
  CHECK(g.op == core::Op::Toggle);
  CHECK(g.entity == core::kGroupTarget);
  CHECK(g.attr == id);
  CHECK(h.buttons.uses_group(id));
}

TEST_CASE("pointing a key at a group does not pretend the remote sends that code") {
  // `seen` means "this device sent this code itself". The hub reads it to decide whether a
  // double press is one it has to count: marking it here would quietly stop the counting.
  Home h;
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256]})").ok);
  const std::string id = std::to_string(h.put_id);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"double","op":"toggle","group":)" + id + "}").ok);
  const auto* b = h.buttons.find(0x0104);
  REQUIRE(b != nullptr);
  CHECK((b->seen & core::seen_bit(hubproto::attr::ButtonEvent::Double)) == 0);
  CHECK(h.buttons.wants_synthesis(0x0104));
}

TEST_CASE("button.set refuses a group that does not exist") {
  Home h;
  h.heard(hubproto::attr::ButtonEvent::On);
  const auto o = h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","group":42})");
  CHECK_FALSE(o.ok);
  CHECK(o.err == Err::NotFound);
  CHECK(std::string(o.msg).find("group") != std::string::npos);
}

TEST_CASE("group.put takes a fifteen-character Cyrillic name") {
  // 15 code points, 30 bytes: exactly what the hub tells the person it allows, and what the
  // app's own field lets them type.
  Home h;
  const auto o = h.group_put(
      "{\"name\":\"\xD0\x9B\xD0\xB0\xD0\xBC\xD0\xBF\xD1\x8B \xD0\xB2 \xD1\x81\xD0\xBF\xD0\xB0\xD0"
      "\xBB\xD1\x8C\xD0\xBD\xD0\xB5\",\"visible\":true,\"members\":[256,257]}");
  REQUIRE(o.ok);
  const auto* g = h.groups.find_by_id(h.put_id);
  REQUIRE(g != nullptr);
  CHECK(std::string(g->name) == "Лампы в спальне");
}

TEST_CASE("group.put puts a group in the room its members share") {
  // The group stands in the grid for the devices it hides, so it belongs where they were. The
  // app does not have to say so: the hub already knows where each device lives.
  Home h;
  REQUIRE(h.reg.set_room(0x0100, "Office"));
  REQUIRE(h.reg.set_room(0x0101, "Office"));
  const auto o = h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257]})");
  REQUIRE(o.ok);
  const auto* g = h.groups.find_by_id(h.put_id);
  REQUIRE(g != nullptr);
  CHECK(std::string(g->room) == "Office");
}

TEST_CASE("group.put leaves the room empty when the members live apart") {
  Home h;
  REQUIRE(h.reg.set_room(0x0100, "Office"));
  REQUIRE(h.reg.set_room(0x0101, "Kitchen"));
  const auto o = h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257]})");
  REQUIRE(o.ok);
  const auto* g = h.groups.find_by_id(h.put_id);
  REQUIRE(g != nullptr);
  CHECK(std::string(g->room).empty());
}

TEST_CASE("group.put keeps the room the request names") {
  Home h;
  REQUIRE(h.reg.set_room(0x0100, "Office"));
  REQUIRE(h.reg.set_room(0x0101, "Office"));
  const auto o = h.group_put(R"({"name":"Lamps","visible":true,"room":"Hall","members":[256,257]})");
  REQUIRE(o.ok);
  CHECK(std::string(h.groups.find_by_id(h.put_id)->room) == "Hall");
}

TEST_CASE("a group that belongs to a key is given no room") {
  Home h;
  REQUIRE(h.reg.set_room(0x0100, "Office"));
  REQUIRE(h.reg.set_room(0x0101, "Office"));
  const auto o = h.group_put(R"({"visible":false,"members":[256,257]})");
  REQUIRE(o.ok);
  CHECK(std::string(h.groups.find_by_id(h.put_id)->room).empty());
}

TEST_CASE("button.bind takes a whole group, so one key switches every lamp with no hub") {
  Home h;
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257]})").ok);
  const std::uint8_t gid = h.put_id;
  const auto o = h.button_bind_group(R"({"entity":260,"group":)" + std::to_string(gid) + "}");
  REQUIRE(o.ok);
  CHECK(h.bound_gid == gid);
  CHECK(h.buttons.bound_group(0x0104) == gid);
  CHECK(h.buttons.is_bound(0x0104));
  // The group may not be deleted while a key is bound to it: ids are handed out again.
  CHECK(h.group_del(R"({"id":)" + std::to_string(gid) + "}").err == Err::BadArgs);
  // Unbinding gives the key back, and then the group can go.
  REQUIRE(h.button_unbind(R"({"entity":260})").ok);
  CHECK(h.buttons.bound_group(0x0104) == 0);
  CHECK(h.group_del(R"({"id":)" + std::to_string(gid) + "}").ok);
}

TEST_CASE("button.bind refuses a group the radio could never reach") {
  Home h;
  CHECK(h.button_bind_group(R"({"entity":260,"group":9})").err == Err::NotFound);
  CHECK(h.button_bind_group(R"({"entity":260})").err == Err::BadArgs);
  CHECK(h.button_bind_group(R"({"entity":260,"group":0})").err == Err::BadArgs);
  CHECK(h.button_bind_group(R"({"entity":260,"group":"two"})").err == Err::BadArgs);

  // A group with a device on another chip: the Zigbee coordinator cannot bind a remote to a
  // Matter lamp, and a binding the radio cannot make leaves the remote doing nothing at all.
  declare(h.reg, 3, 0x0300, hubproto::DeviceType::Switch, {{0x01, ValueType::Bool, 0x07}});
  REQUIRE(h.group_put(R"({"name":"Mixed","visible":true,"members":[256,768]})").ok);
  const auto o = h.button_bind_group(R"({"entity":260,"group":)" + std::to_string(h.put_id) + "}");
  CHECK(o.err == Err::BadArgs);
  CHECK(std::string(o.msg).find("radio") != std::string::npos);
  CHECK(h.buttons.find(0x0104) == nullptr);  // nothing was written

  // A key that carries functions is not bound: binding would silence them without saying so.
  REQUIRE(h.group_put(R"({"name":"Lamps","visible":true,"members":[256,257]})").ok);
  const std::uint8_t gid = h.put_id;
  h.heard(hubproto::attr::ButtonEvent::On);
  REQUIRE(h.button_set(R"({"entity":260,"gesture":"on","op":"toggle","target":257})").ok);
  CHECK(h.button_bind_group(R"({"entity":260,"group":)" + std::to_string(gid) + "}").err ==
        Err::BadArgs);
}

// ---- automations: one family of requests ----------------------------------

TEST_CASE("the hub picks the table from what starts the automation") {
  Home h;
  REQUIRE(h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"any"},
                         "then":[{"entity":257,"attr":1,"value":true}]})").ok);
  CHECK(h.rules.rule_count() == 1);
  CHECK(h.sched.active_count() == 0);

  REQUIRE(h.auto_add(R"({"time":"22:00","then":[{"entity":256,"action":"off"}]})").ok);
  CHECK(h.sched.active_count() == 1);

  REQUIRE(h.auto_add(R"({"then":[{"entity":256,"action":"off","after":600}]})").ok);
  CHECK(h.timers.active_count() == 1);

  CHECK(h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"any"},"time":"22:00",
                       "then":[{"entity":256,"action":"off"}]})").err == Err::BadArgs);
}

TEST_CASE("then takes a list, and each item may carry its own after") {
  Home h;
  const auto o = h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"any"},"then":[
      {"entity":256,"action":"off"},
      {"entity":257,"attr":1,"value":true,"after":1800}]})");
  REQUIRE_MESSAGE(o.ok, o.msg);
  const Rule* r = h.rules.find_by_id(static_cast<std::uint8_t>(o.index));
  REQUIRE(r != nullptr);
  REQUIRE(r->actions.count == 2);
  CHECK(r->actions.items[0].entity == 256);
  CHECK(r->actions.items[0].delay_s == 0);
  CHECK(r->actions.items[1].entity == 257);
  CHECK(r->actions.items[1].delay_s == 1800);
}

TEST_CASE("an action may be a device, a scene or a visible group") {
  Home h;
  REQUIRE(h.scene_put(R"({"name":"evening","actions":[{"entity":256,"attr":1,"value":false}]})").ok);
  REQUIRE(h.group_put(R"({"name":"lamps","members":[256,257]})").ok);
  const std::uint8_t gid = h.put_id;

  const auto o = h.auto_add(std::string(R"({"time":"22:00","then":[)") +
                            R"({"entity":256,"action":"off"},)" +
                            R"({"scene":"evening"},)" +
                            R"({"group":)" + std::to_string(gid) + R"(,"action":"toggle"}]})");
  REQUIRE_MESSAGE(o.ok, o.msg);
  const auto* s = h.sched.find_by_id(static_cast<std::uint8_t>(o.index));
  REQUIRE(s != nullptr);
  REQUIRE(s->actions.count == 3);
  CHECK(s->actions.items[0].entity == 256);
  CHECK(s->actions.items[1].entity == core::kSceneTarget);
  CHECK(s->actions.items[2].entity == core::kGroupTarget);
  CHECK(s->actions.items[2].attr == gid);
  CHECK(s->actions.items[2].value == Value::make_u8(2));  // toggle
}

TEST_CASE("more than eight actions is refused") {
  Home h;
  std::string then = R"({"time":"22:00","then":[)";
  for (int i = 0; i < 9; ++i) {
    if (i) then += ",";
    then += R"({"then":[{"entity":256,"action":"off"}]})";
  }
  then += "]}";
  CHECK(h.auto_add(then).err == Err::TableFull);
  CHECK(h.sched.active_count() == 0);
}

TEST_CASE("a read-only attribute in then is refused") {
  Home h;
  CHECK(h.auto_add(R"({"time":"22:00","then":[{"entity":256,"attr":19,"value":5}]})").err == Err::ReadOnly);
  CHECK(h.auto_add(R"({"time":"22:00","then":[{"entity":259,"action":"off"}]})").err == Err::BadArgs);
}

TEST_CASE("an after longer than seven days is refused") {
  Home h;
  CHECK(h.auto_add(R"({"time":"22:00","then":[{"entity":256,"action":"off","after":604801}]})").err == Err::BadArgs);
  CHECK(h.auto_add(R"({"time":"22:00","then":[{"entity":256,"action":"off","after":604800}]})").ok);
}

TEST_CASE("a name that is not a valid entity name is refused") {
  Home h;
  const char* body = R"(,"then":[{"entity":256,"action":"off"}]})";
  CHECK(h.auto_add(std::string(R"({"time":"22:00","name":"  ")") + body).err == Err::BadArgs);
  CHECK(h.auto_add(std::string(R"({"time":"22:00","name":"0x10")") + body).err == Err::BadArgs);
  CHECK(h.auto_add(std::string(R"({"time":"22:00","name":"sixteen characte")") + body).err == Err::BadArgs);
  const auto o = h.auto_add(std::string(R"({"time":"22:00","name":"Evening lights")") + body);
  REQUIRE(o.ok);
  CHECK(std::string(h.sched.find_by_id(static_cast<std::uint8_t>(o.index))->name) == "Evening lights");
}

TEST_CASE("a timer needs a delay on every step") {
  Home h;
  CHECK(h.auto_add(R"({"then":[{"entity":256,"action":"off"}]})").err == Err::BadArgs);
  CHECK(h.auto_add(R"({"then":[{"entity":256,"action":"off","after":60},
                               {"then":[{"entity":257,"action":"off"}]}]})").err == Err::BadArgs);
  CHECK(h.timers.active_count() == 0);
}

TEST_CASE("automation.set edits in place and keeps the id; an unknown id is not found") {
  Home h;
  const auto o = h.auto_add(R"({"time":"22:00","then":[{"entity":256,"action":"off"}]})");
  REQUIRE(o.ok);
  const std::uint8_t id = static_cast<std::uint8_t>(o.index);

  CHECK(h.auto_set(std::string(R"({"id":)") + std::to_string(id) +
                   R"(,"time":"23:00","then":[{"entity":257,"action":"on"}]})").ok);
  CHECK(h.sched.active_count() == 1);
  const auto* s = h.sched.find_by_id(id);
  REQUIRE(s != nullptr);
  CHECK(s->minute_of_day == 23 * 60);
  CHECK(s->actions.items[0].entity == 257);

  CHECK(h.auto_set(R"({"id":200,"time":"23:00","then":[{"entity":257,"action":"on"}]})").err == Err::NotFound);
  CHECK(h.auto_set(R"({"time":"23:00","then":[{"entity":257,"action":"on"}]})").err == Err::BadArgs);
}

TEST_CASE("automation.set refuses a one-off whose date has gone by") {
  Home h;
  const std::int32_t today = core::civil_day_number(2026, 10, 12);
  const auto o = h.auto_add(R"({"time":"19:00","date":"2026-10-20","then":[{"entity":256,"action":"on"}]})", today);
  REQUIRE(o.ok);
  const std::string id = std::to_string(o.index);
  CHECK(h.auto_set("{\"id\":" + id + R"(,"time":"19:00","date":"2026-10-11","then":[{"entity":256,"action":"on"}]})", today)
            .err == Err::BadArgs);
  CHECK(h.auto_set("{\"id\":" + id + R"(,"time":"19:00","date":"2026-10-21","then":[{"entity":256,"action":"on"}]})", today).ok);
}

TEST_CASE("automation.enable switches a rule or a schedule off; a timer has no switch") {
  Home h;
  const auto rule = h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"any"},
                                   "then":[{"entity":257,"attr":1,"value":true}]})");
  REQUIRE(rule.ok);
  CHECK(h.auto_enable("{\"id\":" + std::to_string(rule.index) + ",\"on\":false}").ok);
  CHECK_FALSE(h.rules.find_by_id(static_cast<std::uint8_t>(rule.index))->enabled);
  CHECK(h.auto_enable("{\"id\":" + std::to_string(rule.index) + ",\"on\":true}").ok);
  CHECK(h.rules.find_by_id(static_cast<std::uint8_t>(rule.index))->enabled);

  const auto timer = h.auto_add(R"({"then":[{"entity":256,"action":"off","after":600}]})");
  REQUIRE(timer.ok);
  CHECK(h.auto_enable("{\"id\":" + std::to_string(timer.index) + ",\"on\":false}").err == Err::BadArgs);
  CHECK(h.auto_enable(R"({"id":200,"on":false})").err == Err::NotFound);
}

TEST_CASE("automation.enable reads the word the clients send") {
  // The app, the console, hub-check and the protocol document all say `on`; a hub that
  // reads something else answers bad_args to every switch, and nothing in the suites
  // notices, because the test was written from the hub's own side.
  Home h;
  const auto rule = h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"any"},
                                   "then":[{"entity":257,"attr":1,"value":true}]})");
  REQUIRE(rule.ok);
  const auto id = std::to_string(rule.index);
  CHECK(h.auto_enable("{\"id\":" + id + ",\"on\":false}").ok);
  CHECK_FALSE(h.rules.find_by_id(static_cast<std::uint8_t>(rule.index))->enabled);
  CHECK(h.auto_enable("{\"id\":" + id + ",\"on\":true}").ok);
  CHECK(h.rules.find_by_id(static_cast<std::uint8_t>(rule.index))->enabled);
  // Saying nothing at all is still an error, and it names the word the client should send.
  CHECK(h.auto_enable("{\"id\":" + id + "}").err == Err::BadArgs);
}

TEST_CASE("automation.del by id removes that one, and the others keep their ids") {
  Home h;
  const char* body = R"({"time":"22:00","then":[{"entity":256,"action":"off"}]})";
  const auto a = h.auto_add(body);
  const auto b = h.auto_add(body);
  const auto c = h.auto_add(body);
  REQUIRE((a.ok && b.ok && c.ok));
  CHECK(a.index != b.index);

  CHECK(h.auto_del("{\"id\":" + std::to_string(b.index) + "}").ok);
  CHECK(h.sched.active_count() == 2);
  CHECK(h.sched.find_by_id(static_cast<std::uint8_t>(a.index)) != nullptr);
  CHECK(h.sched.find_by_id(static_cast<std::uint8_t>(c.index)) != nullptr);
  CHECK(h.sched.find_by_id(static_cast<std::uint8_t>(b.index)) == nullptr);

  CHECK(h.auto_del("{\"id\":" + std::to_string(b.index) + "}").err == Err::NotFound);

  // A new automation never takes the number that just went away.
  const auto d = h.auto_add(body);
  REQUIRE(d.ok);
  CHECK(d.index != b.index);
}

TEST_CASE("deleting a timer takes away every step it was still waiting on") {
  Home h;
  const auto o = h.auto_add(R"({"then":[{"entity":256,"action":"off","after":600},
                                        {"entity":257,"action":"off","after":1200}]})");
  REQUIRE_MESSAGE(o.ok, o.msg);
  CHECK(h.timers.active_count() == 2);
  CHECK(h.auto_del("{\"id\":" + std::to_string(o.index) + "}").ok);
  CHECK(h.timers.active_count() == 0);
}

TEST_CASE("turning an automation off takes away the steps it was still waiting on") {
  Home h;
  const auto o = h.auto_add(R"({"when":{"entity":258,"attr":80,"op":"any"},
                                "then":[{"entity":257,"attr":1,"value":true}]})");
  REQUIRE(o.ok);
  const std::uint8_t id = static_cast<std::uint8_t>(o.index);
  // the rule has already fired once and a later step is waiting
  core::Action later{};
  later.entity = 256;
  later.attr = 1;
  later.value = Value::make_bool(false);
  later.delay_s = 1800;
  REQUIRE(h.timers.arm(id, false, "Heater", later, 5000, 1000000) >= 0);
  CHECK(h.timers.active_count() == 1);

  CHECK(h.auto_enable("{\"id\":" + std::to_string(o.index) + ",\"on\":false}").ok);
  CHECK(h.timers.active_count() == 0);  // the switch stops what was in flight too
}

TEST_CASE("an edit that does not fit leaves the automation as it was") {
  Home h;
  const char* sched = R"({"time":"22:00","then":[{"entity":256,"action":"off"}]})";
  const auto keep = h.auto_add(sched);
  REQUIRE(keep.ok);
  // fill the rule table, so turning this schedule into a rule cannot fit
  for (int i = 0; i < 4; ++i) REQUIRE(h.auto_add(kRule).ok);

  const auto o = h.auto_set("{\"id\":" + std::to_string(keep.index) +
                            R"(,"when":{"entity":258,"attr":80,"op":"any"},)"
                            R"("then":[{"entity":257,"attr":1,"value":true}]})");
  CHECK(o.err == Err::TableFull);
  const auto* s = h.sched.find_by_id(static_cast<std::uint8_t>(keep.index));
  REQUIRE(s != nullptr);  // the schedule is still there
  CHECK(s->minute_of_day == 22 * 60);
}

TEST_CASE("an automation can be edited in place even when its table is full") {
  Home h;
  std::vector<std::int64_t> made;
  for (int i = 0; i < 4; ++i) {
    const auto o = h.auto_add(kRule);
    REQUIRE(o.ok);
    made.push_back(o.index);
  }
  CHECK(h.auto_add(kRule).err == Err::TableFull);  // the table really is full
  const auto o = h.auto_set("{\"id\":" + std::to_string(made[0]) +
                            R"(,"when":{"entity":258,"attr":80,"op":"any"},)"
                            R"("then":[{"entity":257,"attr":2,"value":5}]})");
  REQUIRE_MESSAGE(o.ok, o.msg);
  CHECK(h.rules.find_by_id(static_cast<std::uint8_t>(made[0]))->actions.first().attr == 2);
}

// The request that took the real hub down (hub-check, 25.12.2026): a rule whose trigger
// names an entity that does not exist. The answer was right — `not_found`, "when: no such
// entity" — and the brain then jumped to the address of the string literal "when" and
// panicked (InstructionFetchError at 0x3c134158, which is "when" in .flash.rodata).
// The host suite never asked for an unknown trigger, so nothing here saw it.
TEST_CASE("automation.add refuses a trigger entity that does not exist") {
  Home f;
  const auto o = f.auto_add(R"({"when":{"entity":65000,"attr":19,"op":">","value":65000},)"
                            R"("then":[{"entity":256,"attr":1,"value":false}]})");
  CHECK_FALSE(o.ok);
  CHECK(o.err == Err::NotFound);
  CHECK(std::string(o.msg) == "when: no such entity");
  CHECK(f.rules.rule_count() == 0);
}

// The refusal message is built without printf: on the hub it is the deepest frame of the
// request path, and that is what overran the main task's stack (see the panic above). The
// words must stay exactly what they were, truncation included.
TEST_CASE("a refusal names the place and the reason, and fits its buffer") {
  Home f;
  CHECK(std::string(f.auto_add(R"({"when":{"entity":65000,"attr":19,"op":">","value":1},)"
                               R"("then":[{"entity":256,"attr":1,"value":false}]})").msg)
        == "when: no such entity");
  CHECK(std::string(f.auto_add(R"({"when":{"entity":256,"attr":200,"op":">","value":1},)"
                               R"("then":[{"entity":256,"attr":1,"value":false}]})").msg)
        == "when: no such attribute");
  CHECK(std::string(f.auto_add(R"({"when":{"attr":19,"op":">","value":1},)"
                               R"("then":[{"entity":256,"attr":1,"value":false}]})").msg)
        == "when: entity");
  // A scene action says which item is wrong, by index.
  CHECK(std::string(f.scene_put(R"({"name":"n","actions":[{"entity":256,"attr":1,"value":true},)"
                                R"({"entity":65000,"attr":1,"value":true}]})").msg)
        == "actions[1]: no such entity");
}
