#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "core/app_protocol.hpp"
#include "core/device_keys.hpp"
#include "core/group_table.hpp"
#include "core/entity_registry.hpp"

using namespace core;
using namespace core::app;
using hubproto::Value;
using hubproto::ValueType;

namespace {

using BigReader = BasicJsonReader<4096>;  // the hub's own frames are bigger than client messages

ClientMsg decode(const std::string& s, JsonReader& r) { return decode_client(r, s.data(), s.size()); }
ClientMsg decode(const std::string& s) {
  JsonReader r;
  return decode(s, r);
}

using Registry = EntityRegistry<>;

void declare(Registry& reg, std::uint8_t chip, std::uint16_t id, hubproto::DeviceType dt,
             std::initializer_list<hubproto::AttrDecl> attrs) {
  std::vector<hubproto::AttrDecl> a(attrs);
  std::array<std::uint8_t, 64> buf{};
  auto r = hubproto::encode_declare(id, dt, a.data(), static_cast<std::uint8_t>(a.size()), nullptr, buf.data(), buf.size());
  REQUIRE(r.ok);
  hubproto::DeclareView v{};
  REQUIRE(hubproto::decode_declare(buf.data(), r.len, v));
  REQUIRE(reg.declare(chip, v));
}

}  // namespace

// ---- decoding ------------------------------------------------------------------

TEST_CASE("decode_client: hello") {
  auto m = decode(R"({"type":"hello","v":1,"token":"s3cr3t","client":"app/0.1"})");
  CHECK(m.kind == ClientMsg::Kind::Hello);
  CHECK(m.v == 1);
  CHECK(m.token_ok);
  CHECK(std::string(m.token) == "s3cr3t");
  CHECK(std::string(m.client) == "app/0.1");

  m = decode(R"({"type":"hello","v":1})");  // no token
  CHECK(m.kind == ClientMsg::Kind::Hello);
  CHECK_FALSE(m.token_ok);

  m = decode(R"({"type":"hello","v":1,"token":123})");  // not a string
  CHECK_FALSE(m.token_ok);

  m = decode(std::string(R"({"type":"hello","v":1,"token":")") + std::string(65, 'x') + "\"}");  // too long
  CHECK_FALSE(m.token_ok);
  m = decode(std::string(R"({"type":"hello","v":1,"token":")") + std::string(64, 'x') + "\"}");  // exactly the limit
  CHECK(m.token_ok);

  m = decode(R"({"type":"hello","token":"x"})");  // no version
  CHECK(m.v == 0);
}

TEST_CASE("decode_client: cmd carries ids and a raw scalar") {
  auto m = decode(R"({"type":"cmd","id":7,"entity":256,"attr":1,"value":false})");
  CHECK(m.kind == ClientMsg::Kind::Cmd);
  CHECK((m.has_id && m.id == 7));
  CHECK((m.has_entity && m.entity == 256));
  CHECK((m.has_attr && m.attr == 1));
  CHECK(m.value.kind == Scalar::Kind::Bool);
  CHECK_FALSE(m.value.b);

  m = decode(R"({"type":"cmd","id":1,"entity":1,"attr":3,"value":[100,200]})");
  CHECK(m.value.kind == Scalar::Kind::Pair);
  CHECK((m.value.x == 100 && m.value.y == 200));
  m = decode(R"({"type":"cmd","id":1,"entity":1,"attr":2,"value":1.5})");
  CHECK(m.value.kind == Scalar::Kind::Float);
  m = decode(R"({"type":"cmd","id":1,"entity":1,"attr":2,"value":"x"})");
  CHECK(m.value.kind == Scalar::Kind::None);
  m = decode(R"({"type":"cmd","entity":1,"attr":2,"value":1})");  // no id
  CHECK_FALSE(m.has_id);
  m = decode(R"({"type":"cmd","id":-1,"entity":1,"attr":2,"value":1})");
  CHECK_FALSE(m.has_id);
  m = decode(R"({"type":"cmd","id":2147483648,"entity":1,"attr":2,"value":1})");
  CHECK_FALSE(m.has_id);
  m = decode(R"({"type":"cmd","id":1,"entity":"a","attr":2,"value":1})");
  CHECK_FALSE(m.has_entity);
}

TEST_CASE("decode_client: req exposes op and args to the caller") {
  JsonReader r;
  const std::string text = R"({"type":"req","id":8,"op":"name.set","args":{"entity":256,"name":"kitchen"}})";
  auto m = decode(text, r);
  CHECK(m.kind == ClientMsg::Kind::Req);
  CHECK(std::string(m.op) == "name.set");
  REQUIRE(m.args >= 0);
  char name[16];
  REQUIRE(r.get_string(r.find(m.args, "name"), name, sizeof(name)));
  CHECK(std::string(name) == "kitchen");
  CHECK(decode(R"({"type":"req","id":1,"op":"reboot"})").args == -1);
  CHECK(std::string(decode(R"({"type":"req","id":1})").op).empty());
}

TEST_CASE("decode_client: unknown and invalid frames") {
  CHECK(decode(R"({"type":"subscribe"})").kind == ClientMsg::Kind::Unknown);
  CHECK(decode(R"({"type":42})").kind == ClientMsg::Kind::Unknown);
  CHECK(decode(R"({"type":"averyveryverylongtype"})").kind == ClientMsg::Kind::Unknown);
  CHECK(decode(R"({"id":1})").kind == ClientMsg::Kind::Invalid);
  CHECK(decode("[]").kind == ClientMsg::Kind::Invalid);
  CHECK(decode("not json").kind == ClientMsg::Kind::Invalid);
  CHECK(decode("").kind == ClientMsg::Kind::Invalid);
  CHECK(decode(R"({"type":"cmd")").kind == ClientMsg::Kind::Invalid);
  CHECK(decode(std::string(kMaxFrame + 1, ' ')).kind == ClientMsg::Kind::Invalid);
}

// ---- value conversion -------------------------------------------------------------

namespace {
Scalar S_bool(bool b) { Scalar s; s.kind = Scalar::Kind::Bool; s.b = b; return s; }
Scalar S_int(std::int64_t i) { Scalar s; s.kind = Scalar::Kind::Int; s.i = i; return s; }
Scalar S_float(double f) { Scalar s; s.kind = Scalar::Kind::Float; s.f = f; return s; }
Scalar S_pair(std::int64_t x, std::int64_t y) { Scalar s; s.kind = Scalar::Kind::Pair; s.x = x; s.y = y; return s; }
}  // namespace

TEST_CASE("to_value enforces the attribute's type and range") {
  Value v{};
  CHECK((to_value(S_bool(true), ValueType::Bool, v) && v.as_bool()));
  CHECK_FALSE(to_value(S_int(1), ValueType::Bool, v));  // 1 is not a bool

  CHECK((to_value(S_int(0), ValueType::U8, v) && v.as_u8() == 0));
  CHECK((to_value(S_int(255), ValueType::U8, v) && v.as_u8() == 255));
  CHECK_FALSE(to_value(S_int(256), ValueType::U8, v));
  CHECK_FALSE(to_value(S_int(-1), ValueType::U8, v));
  CHECK_FALSE(to_value(S_bool(true), ValueType::U8, v));
  CHECK_FALSE(to_value(S_float(1.5), ValueType::U8, v));

  CHECK((to_value(S_int(-32768), ValueType::I16, v) && v.as_i16() == -32768));
  CHECK_FALSE(to_value(S_int(32768), ValueType::I16, v));
  CHECK((to_value(S_int(65535), ValueType::U16, v) && v.as_u16() == 65535));
  CHECK_FALSE(to_value(S_int(65536), ValueType::U16, v));
  CHECK((to_value(S_int(0xFFFFFFFFLL), ValueType::U32, v) && v.as_u32() == 0xFFFFFFFFu));
  CHECK_FALSE(to_value(S_int(0x100000000LL), ValueType::U32, v));
  CHECK((to_value(S_int(7), ValueType::Enum8, v) && v.as_enum8() == 7));

  CHECK((to_value(S_float(1.5), ValueType::F32, v) && v.as_f32() == doctest::Approx(1.5f)));
  CHECK((to_value(S_int(3), ValueType::F32, v) && v.as_f32() == doctest::Approx(3.0f)));
  CHECK_FALSE(to_value(S_bool(true), ValueType::F32, v));

  std::uint16_t x = 0, y = 0;
  CHECK(to_value(S_pair(100, 65535), ValueType::XyColor, v));
  v.as_xy(x, y);
  CHECK((x == 100 && y == 65535));
  CHECK_FALSE(to_value(S_pair(-1, 0), ValueType::XyColor, v));
  CHECK_FALSE(to_value(S_pair(0, 65536), ValueType::XyColor, v));
  CHECK_FALSE(to_value(S_int(1), ValueType::XyColor, v));
  CHECK_FALSE(to_value(Scalar{}, ValueType::Bool, v));
}

// ---- encoders -------------------------------------------------------------------------

TEST_CASE("single-frame encoders produce the documented JSON") {
  char buf[512];
  {
    JsonWriter w(buf, sizeof(buf));
    encode_welcome(w, HubInfo{"home", "7843023", 1781000000, "UTC", true});
    CHECK(std::string(w.c_str()) == R"({"type":"welcome","v":1,"hub":{"name":"home","fw":"7843023","time":1781000000,"tz":"UTC","synced":true,"location":null,"wifi":null,"sun":null}})");
  }
  {
    HubInfo h{"home", "7843023", 1781000000, "UTC", true};
    h.has_location = true;
    h.lat = 50.08;
    h.lon = -14.43;
    h.has_sun = true;
    h.sun_rise = 6 * 60 + 12;
    h.sun_set = 20 * 60 + 1;
    JsonWriter w(buf, sizeof(buf));
    encode_welcome(w, h);
    CHECK(std::string(w.c_str()) == R"({"type":"welcome","v":1,"hub":{"name":"home","fw":"7843023","time":1781000000,"tz":"UTC","synced":true,"location":{"lat":50.08,"lon":-14.43},"wifi":null,"sun":{"rise":"06:12","set":"20:01"}}})");
    h.has_wifi = true;
    std::strcpy(h.wifi_ssid, "Home \"5G\"");
    h.wifi_rssi = -61;
    std::strcpy(h.wifi_ip, "192.168.0.202");
    JsonWriter ww(buf, sizeof(buf));
    encode_welcome(ww, h);
    CHECK(std::string(ww.c_str()).find(R"("wifi":{"ssid":"Home \"5G\"","rssi":-61,"ip":"192.168.0.202"})") != std::string::npos);
    JsonWriter e(buf, sizeof(buf));
    encode_hub(e, h);
    CHECK(std::string(e.c_str()).rfind(R"({"type":"hub","hub":{"name":"home")", 0) == 0);
    CHECK(std::string(e.c_str()).find(R"("location":{"lat":50.08,"lon":-14.43})") != std::string::npos);
  }
  {
    JsonWriter w(buf, sizeof(buf));
    encode_error(w, -1, Err::Unauthorized);
    CHECK(std::string(w.c_str()) == R"({"type":"error","code":"unauthorized"})");
  }
  {
    JsonWriter w(buf, sizeof(buf));
    encode_error(w, 7, Err::BadArgs, "value \"x\"");
    CHECK(std::string(w.c_str()) == R"({"type":"error","id":7,"code":"bad_args","message":"value \"x\""})");
  }
  {
    JsonWriter w(buf, sizeof(buf));
    encode_accepted(w, 7, 12);
    CHECK(std::string(w.c_str()) == R"({"type":"accepted","id":7,"seq":12})");
  }
  {
    JsonWriter w(buf, sizeof(buf));
    encode_ack(w, 7, hubproto::CmdAckStatus::Unreachable);
    CHECK(std::string(w.c_str()) == R"({"type":"ack","id":7,"status":"unreachable"})");
  }
  {
    JsonWriter w(buf, sizeof(buf));
    encode_res_ok(w, 8);
    CHECK(std::string(w.c_str()) == R"({"type":"res","id":8,"ok":true})");
  }
  {
    JsonWriter w(buf, sizeof(buf));
    encode_res_error(w, 8, Err::TableFull);
    CHECK(std::string(w.c_str()) == R"({"type":"res","id":8,"ok":false,"code":"table_full"})");
  }
  {
    JsonWriter w(buf, sizeof(buf));
    encode_time(w, 99, "Europe/Prague", false);
    CHECK(std::string(w.c_str()) == R"({"type":"time","time":99,"tz":"Europe/Prague","synced":false})");
  }
}

TEST_CASE("encode_state renders every value type as JSON-native") {
  char buf[128];
  auto st = [&](const Value& v) {
    JsonWriter w(buf, sizeof(buf));
    encode_state(w, 256, 1, v);
    REQUIRE(w.ok());
    return std::string(w.c_str());
  };
  CHECK(st(Value::make_bool(true)) == R"({"type":"state","entity":256,"attr":1,"value":true})");
  CHECK(st(Value::make_u16(3)) == R"({"type":"state","entity":256,"attr":1,"value":3})");
  CHECK(st(Value::make_i16(-215)) == R"({"type":"state","entity":256,"attr":1,"value":-215})");
  CHECK(st(Value::make_u32(4000000000u)) == R"({"type":"state","entity":256,"attr":1,"value":4000000000})");
  CHECK(st(Value::make_xy(100, 200)) == R"({"type":"state","entity":256,"attr":1,"value":[100,200]})");
  CHECK(st(Value::make_f32(1.5f)) == R"({"type":"state","entity":256,"attr":1,"value":1.5})");
}

TEST_CASE("write_entity: names, rooms, icons, flags, unknown attributes and unreported values") {
  Registry reg;
  declare(reg, 1, 0x0100, hubproto::DeviceType::Switch,
          {{0x01, ValueType::Bool, 0x07}, {0x13, ValueType::U16, 0x05}, {0x77, ValueType::U8, 0x01}});
  REQUIRE(reg.set_value(0x0100, 0x01, Value::make_bool(true)));
  char buf[1024];
  JsonWriter w(buf, sizeof(buf));
  write_entity(w, *reg.find(0x0100), "plug1");
  REQUIRE(w.ok());
  CHECK(std::string(w.c_str()) ==
        R"({"id":256,"name":"plug1","room":null,"icon":null,"chip":1,"device":"switch","attrs":[)"
        R"({"id":1,"name":"on_off","vt":"bool","flags":["r","w","rep"],"value":true},)"
        R"({"id":19,"name":"power_w","vt":"u16","flags":["r","rep"],"value":null},)"
        R"({"id":119,"name":"0x77","vt":"u8","flags":["r"],"value":null}]})");

  JsonWriter w2(buf, sizeof(buf));
  write_entity(w2, *reg.find(0x0100), nullptr);  // unnamed
  CHECK(std::string(w2.c_str()).find(R"("name":null,"room":null,"icon":null,"chip")") != std::string::npos);

  // A device in a room: the room travels with it.
  JsonWriter w3(buf, sizeof(buf));
  write_entity(w3, *reg.find(0x0100), "plug1", "Kitchen");
  CHECK(std::string(w3.c_str()).find(R"("room":"Kitchen")") != std::string::npos);

  // A socket the person says is the kettle: the purpose travels with it, and the
  // app draws the picture from that instead of from the device type.
  JsonWriter w4(buf, sizeof(buf));
  write_entity(w4, *reg.find(0x0100), "plug1", "Kitchen", "kettle");
  CHECK(std::string(w4.c_str()).find(R"("room":"Kitchen","icon":"kettle")") != std::string::npos);
}

TEST_CASE("encoded entities and events parse back as valid JSON with the right shape") {
  Registry reg;
  declare(reg, 1, 0x0100, hubproto::DeviceType::Light, {{0x01, ValueType::Bool, 0x07}, {0x03, ValueType::XyColor, 0x07}});
  reg.set_value(0x0100, 0x03, Value::make_xy(1, 2));
  char buf[1024];
  JsonWriter w(buf, sizeof(buf));
  encode_entity_event(w, *reg.find(0x0100), "lamp");
  REQUIRE(w.ok());
  JsonReader r;
  REQUIRE(r.parse(w.c_str(), w.size()));
  CHECK(r.string_equals(r.find(r.root(), "type"), "entity"));
  const int e = r.find(r.root(), "entity");
  REQUIRE(e >= 0);
  CHECK(r.count(r.find(e, "attrs")) == 2);

  JsonWriter w2(buf, sizeof(buf));
  encode_entity_removed(w2, 0x0100);
  CHECK(std::string(w2.c_str()) == R"({"type":"entity","op":"remove","id":256})");
}

TEST_CASE("chips: telemetry members appear only when known") {
  char buf[256];
  ChipView c{1, "zigbee", "ready", 129, 0};
  c.has_heap = true;
  c.heap = 377260;
  c.has_crc = true;
  c.crc_errors = 0;
  JsonWriter w(buf, sizeof(buf));
  encode_chip_event(w, c);
  CHECK(std::string(w.c_str()) ==
        R"({"type":"chip","id":1,"label":"zigbee","status":"ready","boot_id":129,"reboots":0,"telemetry":{"heap":377260,"crc_errors":0}})");
  JsonWriter w2(buf, sizeof(buf));
  write_chip(w2, ChipView{2, "thread", "silent", 3, 1});
  CHECK(std::string(w2.c_str()) == R"({"id":2,"label":"thread","status":"silent","boot_id":3,"reboots":1,"telemetry":{}})");
}

TEST_CASE("rules, schedules and timers are encoded like the console lists them") {
  char buf[640];
  {
    Rule r{};
    r.trigger_entity = 1; r.trigger_attr = 0x70; r.match = nullptr; r.op = CmpOp::Always;
    r.action_entity = 256; r.action_attr = 1; r.action_value = Value::make_bool(true);
    r.window_start = 22 * 60; r.window_end = 6 * 60; r.cooldown_s = 300;
    r.has_cond = true; r.cond_entity = 257; r.cond_attr = 0x13; r.cond_op = CmpOp::Gt; r.cond_operand = Value::make_u16(1000);
    JsonWriter w(buf, sizeof(buf));
    write_rule(w, 0, r);
    CHECK(std::string(w.c_str()) ==
          R"({"index":0,"when":{"entity":1,"attr":112,"op":"any"},"then":{"entity":256,"attr":1,"value":true},)"
          R"("between":{"from":"22:00","to":"06:00"},"and":{"entity":257,"attr":19,"op":">","value":1000},"cooldown_s":300})");
  }
  {
    Rule r{};
    r.trigger_entity = 256; r.trigger_attr = 0x13; r.match = nullptr; r.op = CmpOp::Gt; r.operand = Value::make_u16(1500);
    r.action_entity = 256; r.action_attr = 1; r.action_value = Value::make_bool(false);
    JsonWriter w(buf, sizeof(buf));
    write_rule(w, 3, r);
    CHECK(std::string(w.c_str()) ==
          R"({"index":3,"when":{"entity":256,"attr":19,"op":">","value":1500},"then":{"entity":256,"attr":1,"value":false}})");
  }
  using Sched = ScheduleTable<4>;
  Sched t;
  t.add(0x0100, 1, Value::make_bool(false), 22, 0);
  t.add(0x0101, 1, Value::make_u8(2), 6, 30, kWeekdays);
  t.add(0x0102, 1, Value::make_bool(true), 7, 5, kWeekend);
  t.add(0x0103, 1, Value::make_bool(true), 8, 15, 0x0A);  // mon, wed
  CHECK(t.add_point(0x0104, 1, Value::make_bool(false), 19 * 60, kEveryDay, civil_day_number(2026, 10, 20)) == -1);  // table full
  Sched once;
  once.add_point(0x0104, 1, Value::make_bool(false), 19 * 60, kEveryDay, civil_day_number(2026, 10, 20));
  {
    JsonWriter w(buf, sizeof(buf));
    write_schedule(w, 2, *once.get(0));
    CHECK(std::string(w.c_str()) == R"({"index":2,"time":"19:00","days":"once","date":"2026-10-20","entity":260,"attr":1,"action":"off"})");
  }
  const char* expect[] = {
      R"({"index":0,"time":"22:00","days":"daily","entity":256,"attr":1,"action":"off"})",
      R"({"index":1,"time":"06:30","days":"weekdays","entity":257,"attr":1,"action":"toggle"})",
      R"({"index":2,"time":"07:05","days":"weekends","entity":258,"attr":1,"action":"on"})",
      R"({"index":3,"time":"08:15","days":["mon","wed"],"entity":259,"attr":1,"action":"on"})",
  };
  for (std::size_t i = 0; i < 4; ++i) {
    JsonWriter w(buf, sizeof(buf));
    write_schedule(w, i, *t.get(i));
    CHECK(std::string(w.c_str()) == expect[i]);
  }
  JsonWriter w(buf, sizeof(buf));
  write_timer(w, TimerView{0, 256, 1, Value::make_u8(2), 42});
  CHECK(std::string(w.c_str()) == R"({"index":0,"entity":256,"attr":1,"action":"toggle","left_s":42})");
}

// ---- chunked snapshot ----------------------------------------------------------------

namespace {

struct FakeSource {
  std::size_t entities = 0, chips = 0, rules = 0, schedules = 0, timers = 0, scenes = 0, buttons = 0,
              groups = 0, devices = 0;
  std::size_t count(Section s) const {
    switch (s) {
      case Section::Entities: return entities;
      case Section::Chips: return chips;
      case Section::Rules: return rules;
      case Section::Schedules: return schedules;
      case Section::Timers: return timers;
      case Section::Scenes: return scenes;
      case Section::Buttons: return buttons;
      case Section::Groups: return groups;
      case Section::Devices: return devices;
    }
    return 0;
  }
  void write(Section s, std::size_t i, JsonWriter& w) {
    // A deliberately fat item (~120 bytes) so a few dozen need several frames.
    w.begin_object().kv("s", static_cast<int>(s)).kv("i", static_cast<std::int64_t>(i))
        .kv("pad", "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789")
        .end_object();
  }
};

struct Reassembled {
  std::size_t frames = 0, max_frame = 0;
  std::size_t items[kSections] = {};
  bool parts_in_order = true;
  bool last_only_at_end = true;
  bool ok = true;
};

Reassembled run(FakeSource& src, std::size_t soft_limit, std::size_t cap = kMaxFrame) {
  Reassembled out;
  SnapshotCursor c;
  std::vector<char> buf(cap);
  int guard = 0;
  while (!c.done() && guard++ < 1000) {
    JsonWriter w(buf.data(), buf.size());
    const std::uint32_t expect_part = c.part;
    if (!encode_snapshot_part(c, src, w, soft_limit)) { out.ok = false; break; }
    ++out.frames;
    out.max_frame = std::max(out.max_frame, w.size());
    BigReader r;
    if (!r.parse(w.c_str(), w.size())) { out.ok = false; break; }
    std::int64_t part = -1;
    r.get_i64(r.find(r.root(), "part"), part);
    if (part != static_cast<std::int64_t>(expect_part)) out.parts_in_order = false;
    bool last = false;
    r.get_bool(r.find(r.root(), "last"), last);
    if (last != c.done()) out.last_only_at_end = false;
    for (int s = 0; s < kSections; ++s) {
      const int arr = r.find(r.root(), section_key(static_cast<Section>(s)));
      if (arr >= 0) out.items[s] += static_cast<std::size_t>(r.count(arr));
    }
  }
  if (!c.done()) out.ok = false;
  return out;
}

}  // namespace

TEST_CASE("a small snapshot is one frame with part 0 and last=true") {
  FakeSource src{3, 2, 1, 1, 0};
  char buf[kMaxFrame];
  JsonWriter w(buf, sizeof(buf));
  SnapshotCursor c;
  REQUIRE(encode_snapshot_part(c, src, w, 3000));
  CHECK(c.done());
  BigReader r;
  REQUIRE(r.parse(w.c_str(), w.size()));
  std::int64_t part = -1;
  REQUIRE(r.get_i64(r.find(r.root(), "part"), part));
  CHECK(part == 0);
  bool last = false;
  REQUIRE(r.get_bool(r.find(r.root(), "last"), last));
  CHECK(last);
  CHECK(r.count(r.find(r.root(), "entities")) == 3);
  CHECK(r.count(r.find(r.root(), "timers")) == 0);
}

TEST_CASE("a big snapshot is split into parts that each fit a frame and cover every item once") {
  FakeSource src{120, 4, 16, 8, 8};
  const auto got = run(src, 3000);
  CHECK(got.ok);
  CHECK(got.frames > 3);
  CHECK(got.max_frame <= kMaxFrame);
  CHECK(got.parts_in_order);
  CHECK(got.last_only_at_end);
  CHECK(got.items[static_cast<int>(Section::Entities)] == 120);
  CHECK(got.items[static_cast<int>(Section::Chips)] == 4);
  CHECK(got.items[static_cast<int>(Section::Rules)] == 16);
  CHECK(got.items[static_cast<int>(Section::Schedules)] == 8);
  CHECK(got.items[static_cast<int>(Section::Timers)] == 8);
}

TEST_CASE("snapshot parts terminate and stay complete even with a tiny soft limit") {
  FakeSource src{10, 2, 2, 2, 2};
  const auto got = run(src, 1);  // every part carries about one item
  CHECK(got.ok);
  CHECK(got.frames >= 18);
  CHECK(got.items[static_cast<int>(Section::Entities)] == 10);
  CHECK(got.items[static_cast<int>(Section::Timers)] == 2);
  CHECK(got.parts_in_order);
}

TEST_CASE("an empty home still yields exactly one complete snapshot") {
  FakeSource src{};
  const auto got = run(src, 3000);
  CHECK(got.ok);
  CHECK(got.frames == 1);
  CHECK(got.last_only_at_end);
}

TEST_CASE("a source that shrinks between parts does not loop or crash") {
  struct Shrinking : FakeSource {
    int calls = 0;
    std::size_t count(Section s) {
      if (s == Section::Entities && ++calls > 2) return 1;  // was 50 when the first part was cut
      return FakeSource::count(s);
    }
  } src;
  src.entities = 50;
  SnapshotCursor c;
  std::vector<char> buf(kMaxFrame);
  int guard = 0;
  while (!c.done() && guard++ < 50) {
    JsonWriter w(buf.data(), buf.size());
    CHECK(encode_snapshot_part(c, src, w, 600));
    BigReader r;
    CHECK(r.parse(w.c_str(), w.size()));
  }
  CHECK(c.done());
}

TEST_CASE("a Wi-Fi scan result is encoded as a list of networks") {
  struct Net { char ssid[33]; int rssi; bool secure; };
  const Net nets[] = {{"home", -52, true}, {"guest \"open\"", -70, false}};
  char buf[256];
  JsonWriter w(buf, sizeof(buf));
  encode_res_networks(w, 7, nets, 2);
  CHECK(std::string(w.c_str()) == R"({"type":"res","id":7,"ok":true,"result":{"networks":[{"ssid":"home","rssi":-52,"secure":true},{"ssid":"guest \"open\"","rssi":-70,"secure":false}]}})");
  JsonWriter e(buf, sizeof(buf));
  encode_res_networks(e, 8, nets, 0);
  CHECK(std::string(e.c_str()) == R"({"type":"res","id":8,"ok":true,"result":{"networks":[]}})");
}

TEST_CASE("the OTA status is encoded as a state, a percentage, a chip and a line of text") {
  char buf[256];
  JsonWriter w(buf, sizeof(buf));
  encode_res_ok_ota(w, 7, OtaState::Downloading, 42, 1, "downloading 667 KB");
  CHECK(std::string(w.c_str()) ==
        R"({"type":"res","id":7,"ok":true,"result":{"state":"downloading","pct":42,"chip":1,"message":"downloading 667 KB"}})");

  JsonWriter i(buf, sizeof(buf));
  encode_res_ok_ota(i, 8, OtaState::Idle, 0, 0, "no update run since boot");
  CHECK(std::string(i.c_str()) ==
        R"({"type":"res","id":8,"ok":true,"result":{"state":"idle","pct":0,"chip":0,"message":"no update run since boot"}})");

  for (auto s : {OtaState::Idle, OtaState::Downloading, OtaState::Verifying, OtaState::Done, OtaState::Failed}) {
    CHECK(std::string(ota_state_name(s)) != "unknown");
  }
  CHECK(std::string(ota_state_name(OtaState::Verifying)) == "verifying");
  CHECK(std::string(ota_state_name(OtaState::Done)) == "done");
  CHECK(std::string(ota_state_name(OtaState::Failed)) == "failed");

  // A message with a quote in it stays a JSON string.
  JsonWriter q(buf, sizeof(buf));
  encode_res_ok_ota(q, 9, OtaState::Failed, 0, 2, "the chip said \"no\"");
  CHECK(std::string(q.c_str()).find(R"("message":"the chip said \"no\"")") != std::string::npos);
}

TEST_CASE("the access view carries the token, the fingerprint and the relay") {
  char buf[256];
  JsonWriter w(buf, sizeof(buf));
  encode_res_ok_access(w, 3, "12345678", "AA:BB:CC", true, "wss://relay.example.com:9090/tunnel/my-hub");
  CHECK(std::string(w.c_str()) ==
        R"({"type":"res","id":3,"ok":true,"result":{"token":"12345678","fingerprint":"AA:BB:CC","remote":true,"relay_url":"wss://relay.example.com:9090/tunnel/my-hub"}})");

  // Nothing set: empty strings, no relay.
  JsonWriter e(buf, sizeof(buf));
  encode_res_ok_access(e, 4, "", "", false, "");
  CHECK(std::string(e.c_str()) ==
        R"({"type":"res","id":4,"ok":true,"result":{"token":"","fingerprint":"","remote":false,"relay_url":""}})");
}

// ---- Matter commissioning -------------------------------------------------------------------

TEST_CASE("the Matter state is encoded as a name, and the status carries the device it produced") {
  char buf[256];
  JsonWriter w(buf, sizeof(buf));
  encode_res_ok_matter(w, 5, hubproto::MatterState::Scanning, 0, hubproto::MatterCode::Ok, "looking for the device");
  CHECK(std::string(w.c_str()) ==
        R"({"type":"res","id":5,"ok":true,"result":{"state":"scanning","entity":0,"code":"ok","message":"looking for the device"}})");

  JsonWriter d(buf, sizeof(buf));
  encode_res_ok_matter(d, 6, hubproto::MatterState::Done, 0x0301, hubproto::MatterCode::Ok, "the device is in the home");
  CHECK(std::string(d.c_str()) ==
        R"({"type":"res","id":6,"ok":true,"result":{"state":"done","entity":769,"code":"ok","message":"the device is in the home"}})");

  // The push the clients get when the attempt moves on.
  JsonWriter e(buf, sizeof(buf));
  encode_matter_event(e, hubproto::MatterState::Failed, 0, hubproto::MatterCode::NoDevice, "nothing answered");
  CHECK(std::string(e.c_str()) ==
        R"({"type":"matter","state":"failed","entity":0,"code":"no_device","message":"nothing answered"})");

  for (auto s : {hubproto::MatterState::Idle, hubproto::MatterState::Scanning, hubproto::MatterState::Commissioning,
                 hubproto::MatterState::Adding, hubproto::MatterState::Done, hubproto::MatterState::Failed}) {
    CHECK(std::string(matter_state_name(s)) != "unknown");
  }
  CHECK(std::string(matter_state_name(hubproto::MatterState::Commissioning)) == "commissioning");
  for (auto c : {hubproto::MatterCode::Ok, hubproto::MatterCode::NoDevice, hubproto::MatterCode::BadPayload,
                 hubproto::MatterCode::NoSetupHash, hubproto::MatterCode::Busy, hubproto::MatterCode::Unsupported,
                 hubproto::MatterCode::Timeout, hubproto::MatterCode::Failed}) {
    CHECK(std::string(matter_code_name(c)) != "unknown");
  }
  CHECK(std::string(matter_code_name(hubproto::MatterCode::Unsupported)) == "unsupported");
}

TEST_CASE("the commissioning window is answered at once, and its code comes later in the push") {
  char buf[256];

  // The reply to `matter.share`: only that the request was accepted — the code
  // is the device's own and the co-processor has to ask CHIP for it.
  JsonWriter r(buf, sizeof(buf));
  encode_res_ok_matter_share(r, 9, 1798765432);
  CHECK(std::string(r.c_str()) ==
        R"({"type":"res","id":9,"ok":true,"result":{"accepted":true,"expires_at":1798765432}})");

  // The push with the window in it: the code to type and the payload to scan.
  const MatterShareInfo share{"3497-0112-332", "MT:Y.K9042C00KA0648G00", 1798765432};
  JsonWriter p(buf, sizeof(buf));
  encode_matter_event(p, hubproto::MatterState::Idle, 0, hubproto::MatterCode::Ok, "", share);
  CHECK(std::string(p.c_str()) ==
        R"({"type":"matter","state":"idle","entity":0,"code":"ok","message":"","share":{"code":"3497-0112-332","qr":"MT:Y.K9042C00KA0648G00","expires_at":1798765432}})");

  // The same push without a window: the `share` part is absent, not empty.
  JsonWriter n(buf, sizeof(buf));
  encode_matter_event(n, hubproto::MatterState::Idle, 0, hubproto::MatterCode::Ok, "");
  CHECK(std::string(n.c_str()) ==
        R"({"type":"matter","state":"idle","entity":0,"code":"ok","message":""})");
}

TEST_CASE("the Matter attempt has a line to show for every state and code") {
  CHECK(std::string(matter_message(hubproto::MatterState::Done, hubproto::MatterCode::Ok)) ==
        "the device is in the hub now");
  CHECK(std::string(matter_message(hubproto::MatterState::Scanning, hubproto::MatterCode::Ok)) != "");
  CHECK(std::string(matter_message(hubproto::MatterState::Failed, hubproto::MatterCode::NoDevice)) ==
        "the device did not answer");
  CHECK(std::string(matter_message(hubproto::MatterState::Failed, hubproto::MatterCode::BadPayload)) ==
        "the hub did not understand the payload");
  CHECK(std::string(matter_message(hubproto::MatterState::Failed, hubproto::MatterCode::Unsupported)) ==
        "this hub cannot add Matter devices yet");
  CHECK(std::string(matter_message(hubproto::MatterState::Failed, hubproto::MatterCode::Timeout)) ==
        "the device did not answer in time");
  // Every code says something: no empty line reaches the app.
  for (auto c : {hubproto::MatterCode::Ok, hubproto::MatterCode::NoDevice, hubproto::MatterCode::BadPayload,
                 hubproto::MatterCode::NoSetupHash, hubproto::MatterCode::Busy, hubproto::MatterCode::Unsupported,
                 hubproto::MatterCode::Timeout, hubproto::MatterCode::Failed}) {
    CHECK(std::string(matter_message(hubproto::MatterState::Failed, c)) != "");
  }
}

// ---- buttons in the snapshot ---------------------------------------------------------

namespace {

using ButtonMap4 = core::ButtonMap<4>;

const char* scene_named(std::uint8_t id) { return id == 7 ? "evening" : nullptr; }

std::string button_json(const ButtonMap4::Button& b, bool bind_pending) {
  char buf[kMaxFrame];
  JsonWriter w(buf, sizeof(buf));
  write_button(w, b, bind_pending, scene_named);
  REQUIRE(w.ok());
  return std::string(buf, w.size());
}

}  // namespace

TEST_CASE("a button is written with its seen codes and its functions") {
  ButtonMap4 m;
  m.note_seen(0x0104, hubproto::attr::ButtonEvent::On);
  m.note_seen(0x0104, hubproto::attr::ButtonEvent::Off);
  m.note_seen(0x0104, hubproto::attr::ButtonEvent::Up);
  ButtonMap4::Binding t;
  t.op = core::Op::Toggle;
  t.entity = 0x0101;
  REQUIRE(m.set(0x0104, core::Gesture::On, t) == ButtonMap4::Err::Ok);
  ButtonMap4::Binding d;
  d.op = core::Op::DimUp;
  d.entity = 0x0101;
  d.attr = 0x02;
  REQUIRE(m.set(0x0104, core::Gesture::Up, d) == ButtonMap4::Err::Ok);

  const std::string j = button_json(*m.find(0x0104), false);
  CHECK(j.find("\"entity\":260") != std::string::npos);
  CHECK(j.find("\"seen\":[\"on\",\"off\",\"up\"]") != std::string::npos);
  CHECK(j.find("\"bound_to\":0") != std::string::npos);
  CHECK(j.find("\"bind_pending\":false") != std::string::npos);
  CHECK(j.find("{\"gesture\":\"on\",\"op\":\"toggle\",\"target\":257}") != std::string::npos);
  CHECK(j.find("{\"gesture\":\"up\",\"op\":\"dim_up\",\"target\":257}") != std::string::npos);
  // Gestures that do nothing are left out: the app offers keys from `seen`, not from here.
  CHECK(j.find("\"gesture\":\"off\"") == std::string::npos);
}

TEST_CASE("a set function carries its attribute and value") {
  ButtonMap4 m;
  m.note_seen(0x0104, hubproto::attr::ButtonEvent::On);
  ButtonMap4::Binding b;
  b.op = core::Op::Set;
  b.entity = 0x0101;
  b.attr = 0x02;
  b.value = hubproto::Value::make_u8(40);
  REQUIRE(m.set(0x0104, core::Gesture::On, b) == ButtonMap4::Err::Ok);
  const std::string j = button_json(*m.find(0x0104), false);
  CHECK(j.find("\"op\":\"set\"") != std::string::npos);
  CHECK(j.find("\"attr\":2") != std::string::npos);
  CHECK(j.find("\"value\":40") != std::string::npos);
}

TEST_CASE("a scene function is written by name, not by id") {
  ButtonMap4 m;
  m.note_seen(0x0104, hubproto::attr::ButtonEvent::Press);
  ButtonMap4::Binding b;
  b.op = core::Op::Scene;
  b.entity = kSceneTarget;
  b.attr = 7;
  REQUIRE(m.set(0x0104, core::Gesture::Press, b) == ButtonMap4::Err::Ok);
  const std::string j = button_json(*m.find(0x0104), false);
  CHECK(j.find("\"op\":\"scene\"") != std::string::npos);
  CHECK(j.find("\"scene\":\"evening\"") != std::string::npos);
  CHECK(j.find("\"target\"") == std::string::npos);  // a scene is not a device

  b.attr = 9;  // a scene the resolver does not know
  ButtonMap4 gone;
  gone.note_seen(0x0104, hubproto::attr::ButtonEvent::Press);
  REQUIRE(gone.set(0x0104, core::Gesture::Press, b) == ButtonMap4::Err::Ok);
  CHECK(button_json(*gone.find(0x0104), false).find("\"scene\":\"?\"") != std::string::npos);
}

TEST_CASE("a bound button carries bound_to and no gesture functions") {
  ButtonMap4 m;
  m.note_seen(0x0104, hubproto::attr::ButtonEvent::On);
  REQUIRE(m.bind(0x0104, 0x0101) == ButtonMap4::Err::Ok);
  const std::string j = button_json(*m.find(0x0104), true);
  CHECK(j.find("\"bound_to\":257") != std::string::npos);
  CHECK(j.find("\"bind_pending\":true") != std::string::npos);
  CHECK(j.find("\"gestures\":[]") != std::string::npos);
}

TEST_CASE("the snapshot has a buttons section") {
  CHECK(std::string(section_key(Section::Buttons)) == "buttons");
  CHECK(std::string(section_key(Section::Groups)) == "groups");
  // Every section has to be written: a count that drifts from the enum silently drops one.
}

TEST_CASE("the snapshot splits parts with buttons in them") {
  FakeSource src;
  src.entities = 20;
  src.buttons = 12;
  const auto out = run(src, 600);
  CHECK(out.ok);
  CHECK(out.items[static_cast<int>(Section::Buttons)] == 12);
  CHECK(out.frames > 1);
}

TEST_CASE("a key that switches a group is written as a group, not as a device") {
  // The group rides in the binding as a reserved entity id. Printed as `target` it would read
  // as a device 65533 that the app would then fail to find.
  ButtonMap4 m;
  m.note_seen(0x0104, hubproto::attr::ButtonEvent::On);
  ButtonMap4::Binding g;
  g.op = core::Op::Toggle;
  g.entity = core::kGroupTarget;
  g.attr = 7;
  REQUIRE(m.set(0x0104, core::Gesture::On, g) == ButtonMap4::Err::Ok);

  const std::string j = button_json(*m.find(0x0104), false);
  CHECK(j.find("{\"gesture\":\"on\",\"op\":\"toggle\",\"group\":7}") != std::string::npos);
  CHECK(j.find("\"target\"") == std::string::npos);
}

TEST_CASE("a group is written with its members") {
  core::GroupTable<4, 4> t;
  const std::uint16_t members[] = {0x0100, 0x0101};
  const int slot = t.put(0, "Lamps", true, "Office", members, 2, "lamp");
  REQUIRE(slot >= 0);

  char buf[512];
  JsonWriter w(buf, sizeof(buf));
  core::app::write_group(w, *t.get(static_cast<std::size_t>(slot)));
  const std::string j(w.c_str(), w.size());
  CHECK(j.find("\"id\":1") != std::string::npos);
  CHECK(j.find("\"name\":\"Lamps\"") != std::string::npos);
  CHECK(j.find("\"room\":\"Office\"") != std::string::npos);
  CHECK(j.find("\"icon\":\"lamp\"") != std::string::npos);
  CHECK(j.find("\"visible\":true") != std::string::npos);
  CHECK(j.find("\"members\":[256,257]") != std::string::npos);

  // A group that belongs to a key has no name and no room. Both keys are still there — a
  // client never has to tell "absent" from "not set" — and an unset room is null, the same
  // way a device's unset room is, so one test in the app covers both.
  const std::uint16_t one[] = {0x0100};
  const int hidden = t.put(0, "", false, "", one, 1);
  REQUIRE(hidden >= 0);
  JsonWriter w2(buf, sizeof(buf));
  core::app::write_group(w2, *t.get(static_cast<std::size_t>(hidden)));
  const std::string h(w2.c_str(), w2.size());
  CHECK(h.find("\"visible\":false") != std::string::npos);
  CHECK(h.find("\"name\":\"\"") != std::string::npos);
  CHECK(h.find("\"room\":null") != std::string::npos);
  // Nobody has said what that group is: the key is there, empty, like the room's.
  CHECK(h.find("\"icon\":null") != std::string::npos);
}

TEST_CASE("the snapshot carries the groups") {
  FakeSource src{};
  src.groups = 2;
  char buf[kMaxFrame];
  JsonWriter w(buf, sizeof(buf));
  SnapshotCursor c;
  REQUIRE(encode_snapshot_part(c, src, w, 3000));
  CHECK(c.done());
  BigReader r;
  REQUIRE(r.parse(w.c_str(), w.size()));
  const int arr = r.find(r.root(), "groups");
  REQUIRE(arr >= 0);
  CHECK(r.count(arr) == 2);
}

TEST_CASE("the snapshot splits a long list of groups") {
  // 16 groups of 8 devices do not fit one 4 KB frame. Every group must arrive whole: half a
  // group in one part and half in the next would leave the app with a group it cannot read.
  FakeSource src{};
  src.groups = 16;
  const auto out = run(src, 600);
  CHECK(out.ok);
  CHECK(out.frames > 1);
  CHECK(out.items[static_cast<int>(Section::Groups)] == 16);
  CHECK(out.max_frame <= kMaxFrame);
  CHECK(out.parts_in_order);
  CHECK(out.last_only_at_end);
}

TEST_CASE("welcome carries the hub's channel key") {
  char buf[1024];
  JsonWriter w(buf, sizeof(buf));
  HubInfo h{"home", "1.0", 0, "UTC", false};
  // In IK the phone must know the responder's static key BEFORE it can start,
  // so the hub states it everywhere a phone first meets it.
  std::strcpy(h.hub_key, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
  encode_welcome(w, h);
  const std::string s(buf);
  CHECK(s.find("\"hub_key\":\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\"") !=
        std::string::npos);

  // A hub that has not made its key yet says so by leaving the field out,
  // rather than by publishing an empty one a phone might try to use.
  char buf2[1024];
  JsonWriter w2(buf2, sizeof(buf2));
  HubInfo blank{"home", "1.0", 0, "UTC", false};
  encode_welcome(w2, blank);
  CHECK(std::string(buf2).find("hub_key") == std::string::npos);
}

TEST_CASE("a snapshot carries the allowed devices, without their keys") {
  // Who may control this home is part of what the app shows, so it travels in
  // the snapshot with everything else. Which one is "this phone" is not on the
  // wire: one snapshot goes to every client, so no answer would be right for
  // all of them. The app matches its own key's fingerprint instead.
  char buf[256];
  JsonWriter w(buf, sizeof(buf));
  core::DeviceKey d{};
  std::memset(d.pub, 0x11, sizeof(d.pub));
  std::strcpy(d.name, "Anna's phone");
  d.kind = core::DeviceKind::Phone;
  d.last_seen = 1234;
  write_device(w, d);
  const std::string s(buf);
  char fp[20];
  core::DeviceKeys::fingerprint(d.pub, fp);
  CHECK(s.find(std::string("\"fingerprint\":\"") + fp + "\"") != std::string::npos);
  CHECK(s.find("\"name\":\"Anna's phone\"") != std::string::npos);
  CHECK(s.find("\"kind\":\"phone\"") != std::string::npos);
  CHECK(s.find("\"last_seen\":1234") != std::string::npos);
  // The public key itself is NOT in the snapshot: every client would get every
  // other device's key, and the fingerprint is all a person needs to see.
  CHECK(s.find("1111111111") == std::string::npos);

  char buf2[256];
  JsonWriter w2(buf2, sizeof(buf2));
  core::DeviceKey other{};
  std::memset(other.pub, 0x22, sizeof(other.pub));
  std::strcpy(other.name, "spare");
  other.kind = core::DeviceKind::Browser;
  write_device(w2, other);
  const std::string s2(buf2);
  CHECK(s2.find("current") == std::string::npos);
  CHECK(s2.find("\"kind\":\"browser\"") != std::string::npos);
}

TEST_CASE("a phone waiting to be let in is told so, and the household is told it knocked") {
  char buf[256];
  JsonWriter w(buf, sizeof(buf));
  const HubInfo h{"home", "1.0", 1000, "UTC", true};
  core::app::encode_welcome(w, h, false, true);
  // The waiting phone must learn that it is waiting. Without this it sits on a
  // sealed channel receiving nothing and cannot tell "wait for a yes" from
  // "this hub is broken" — and a person stares at a spinner either way.
  CHECK(std::string(buf).find("\"pending\":true") != std::string::npos);
  CHECK(std::string(buf).find("\"setup\"") == std::string::npos);

  JsonWriter w2(buf, sizeof(buf));
  core::app::encode_device_pending(w2, "269K-44P5-MDH6-HFZS", core::DeviceKind::Phone);
  const std::string ev(buf);
  CHECK(ev.find("\"type\":\"device_pending\"") != std::string::npos);
  CHECK(ev.find("\"fingerprint\":\"269K-44P5-MDH6-HFZS\"") != std::string::npos);
  CHECK(ev.find("\"kind\":\"phone\"") != std::string::npos);
}

TEST_CASE("the snapshot carries the waiting phone, so a client that arrives later can still say yes") {
  // Without this, a knock is visible only to whoever had the app open at that
  // second: open it twenty seconds later and there is nothing to approve, while
  // the phone in your hand is still waiting.
  CHECK(std::string(core::app::section_key(core::app::Section::Pending)) == "pending");
  CHECK(core::app::kSections == static_cast<int>(core::app::Section::Pending) + 1);

  char buf[128];
  JsonWriter w(buf, sizeof(buf));
  core::app::write_pending(w, "269K-44P5-MDH6-HFZS", core::DeviceKind::Browser);
  const std::string s(buf);
  CHECK(s.find("\"fingerprint\":\"269K-44P5-MDH6-HFZS\"") != std::string::npos);
  CHECK(s.find("\"kind\":\"browser\"") != std::string::npos);
}
