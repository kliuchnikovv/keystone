#include <doctest/doctest.h>

#include <initializer_list>

#include "core/matter_entity.hpp"

using namespace core::matter;
using hubproto::DeviceType;
using hubproto::Value;
namespace A = hubproto::attr;

namespace {

// An EndpointView over fixed arrays: the struct holds pointers, so the caller owns storage.
struct FakeEndpoint {
  std::uint32_t clusters[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  std::uint16_t types[4] = {0, 0, 0, 0};
  EndpointView view;

  FakeEndpoint(std::uint16_t endpoint_id, std::initializer_list<std::uint32_t> cluster_ids,
               std::initializer_list<std::uint16_t> device_types = {},
               std::uint32_t power_source_features = 0) {
    std::size_t n = 0;
    for (auto c : cluster_ids) clusters[n++] = c;
    view.endpoint_id = endpoint_id;
    view.clusters = clusters;
    view.cluster_count = n;
    n = 0;
    for (auto t : device_types) types[n++] = t;
    view.device_types = types;
    view.device_type_count = n;
    view.power_source_features = power_source_features;
  }
};

const hubproto::AttrDecl* find_attr(const EntityPlan& p, std::uint8_t id) {
  for (std::uint8_t i = 0; i < p.attr_count; ++i) {
    if (p.attrs[i].attr_id == id) return &p.attrs[i];
  }
  return nullptr;
}

const NodeAttr* find_node_attr(const NodeEntity& e, std::uint8_t id) {
  for (std::uint8_t i = 0; i < e.attr_count; ++i) {
    if (e.attrs[i].attr == id) return &e.attrs[i];
  }
  return nullptr;
}

MatterValue as_bool(bool v) {
  MatterValue mv;
  mv.boolean = v;
  return mv;
}

MatterValue as_signed(std::int64_t v) {
  MatterValue mv;
  mv.signed_int = v;
  return mv;
}

MatterValue as_unsigned(std::uint64_t v) {
  MatterValue mv;
  mv.unsigned_int = v;
  return mv;
}

}  // namespace

TEST_CASE("the binding table maps hub attributes to Matter paths and back") {
  const auto* onoff = binding_for_attr(A::kOnOff);
  REQUIRE(onoff != nullptr);
  CHECK(onoff->cluster == kOnOffCluster);
  CHECK(onoff->path == 0x0000);
  CHECK(onoff->type == hubproto::ValueType::Bool);

  const auto* level = binding_for_attr(A::kBrightness);
  REQUIRE(level != nullptr);
  CHECK(level->cluster == kLevelControl);
  CHECK(level->flags == (hubproto::kFlagReadable | hubproto::kFlagWritable | hubproto::kFlagReportable));

  // A read-only sensor attribute is not writable.
  const auto* temp = binding_for_attr(A::kTemperature);
  REQUIRE(temp != nullptr);
  CHECK(temp->cluster == kTemperature);
  CHECK((temp->flags & hubproto::kFlagWritable) == 0);

  // Colour: one hub attribute, one Matter attribute (colour temperature in mireds).
  const auto* ct = binding_for_attr(A::kColorTemp);
  REQUIRE(ct != nullptr);
  CHECK(ct->cluster == kColorControl);
  CHECK(ct->path == 0x0007);

  // The reverse lookup is the same table.
  CHECK(binding_for_path(kTemperature, 0x0000) == temp);
  CHECK(binding_for_path(kOnOffCluster, 0x0000) == onoff);
  CHECK(binding_for_path(0xDEAD, 0x0001) == nullptr);
}

TEST_CASE("an on/off plug becomes a Switch, a light stays a Light") {
  FakeEndpoint plug(1, {kOnOffCluster}, {kOnOffPlugInUnit});
  const auto p = plan_from_endpoint(plug.view);
  CHECK(p.known);
  CHECK(p.device_type == DeviceType::Switch);
  REQUIRE(p.attr_count == 1);
  CHECK(p.attrs[0].attr_id == A::kOnOff);
  CHECK(p.attrs[0].value_type == hubproto::ValueType::Bool);
  CHECK(p.attrs[0].flags == (hubproto::kFlagReadable | hubproto::kFlagWritable | hubproto::kFlagReportable));

  FakeEndpoint bulb(1, {kOnOffCluster}, {0x0100 /* OnOffLight */});
  CHECK(plan_from_endpoint(bulb.view).device_type == DeviceType::Light);

  FakeEndpoint dimmable(2, {kOnOffCluster, kLevelControl}, {0x0101 /* DimmableLight */});
  const auto d = plan_from_endpoint(dimmable.view);
  CHECK(d.device_type == DeviceType::Light);
  REQUIRE(d.attr_count == 2);
  CHECK(find_attr(d, A::kOnOff) != nullptr);
  CHECK(find_attr(d, A::kBrightness) != nullptr);

  // A dimmable plug keeps the plug's device type.
  FakeEndpoint dim_plug(3, {kOnOffCluster, kLevelControl}, {kDimmablePlugInUnit});
  CHECK(plan_from_endpoint(dim_plug.view).device_type == DeviceType::Switch);
}

TEST_CASE("a thermostat is Climate and its LocalTemperature is not declared twice") {
  // The thermostat cluster carries temperature itself, and real devices also expose the
  // standalone TemperatureMeasurement cluster on the same endpoint; the hub has one attribute.
  FakeEndpoint thermostat(1, {kThermostat, kTemperature}, {0x0301 /* Thermostat device type */});
  const auto p = plan_from_endpoint(thermostat.view);
  CHECK(p.known);
  CHECK(p.device_type == DeviceType::Climate);
  CHECK(p.attr_count == 3);
  std::size_t temperatures = 0;
  for (std::uint8_t i = 0; i < p.attr_count; ++i) {
    if (p.attrs[i].attr_id == A::kTemperature) ++temperatures;
  }
  CHECK(temperatures == 1);
  CHECK(find_attr(p, A::kSetpoint) != nullptr);
  CHECK(find_attr(p, A::kMode) != nullptr);
  CHECK((find_attr(p, A::kSetpoint)->flags & hubproto::kFlagWritable) != 0);
}

TEST_CASE("sensors: temperature and humidity on one endpoint, presence and contact get their own type") {
  FakeEndpoint sensor(1, {kTemperature, kHumidity});
  const auto s = plan_from_endpoint(sensor.view);
  CHECK(s.known);
  CHECK(s.device_type == DeviceType::Sensor);
  CHECK(s.attr_count == 2);
  CHECK(find_attr(s, A::kTemperature)->value_type == hubproto::ValueType::I16);
  CHECK(find_attr(s, A::kHumidity)->value_type == hubproto::ValueType::U16);

  FakeEndpoint occupancy(2, {kOccupancy});
  CHECK(plan_from_endpoint(occupancy.view).device_type == DeviceType::Occupancy);

  FakeEndpoint contact(3, {kBooleanState});
  CHECK(plan_from_endpoint(contact.view).device_type == DeviceType::Contact);
}

TEST_CASE("the Power Source cluster is a battery only when its BAT feature says so") {
  // A battery-only endpoint is a Sensor: nothing better describes a PowerSource.
  FakeEndpoint battery(4, {kPowerSource}, {}, kPowerSourceFeatureBattery);
  const auto b = plan_from_endpoint(battery.view);
  CHECK(b.device_type == DeviceType::Sensor);
  REQUIRE(b.attr_count == 1);
  REQUIRE(find_attr(b, A::kBattery) != nullptr);
  CHECK(find_attr(b, A::kBattery)->flags == (hubproto::kFlagReadable | hubproto::kFlagReportable));
  CHECK(battery.view.has_battery());

  // The same cluster on a mains-powered device: the WIRED feature instead of BAT. It is not
  // a battery, so the hub must not declare a battery that will never report anything.
  FakeEndpoint wired(5, {kPowerSource}, {}, kPowerSourceFeatureWired);
  const auto w = plan_from_endpoint(wired.view);
  CHECK(w.device_type == DeviceType::Sensor);
  CHECK(w.attr_count == 0);
  CHECK(find_attr(w, A::kBattery) == nullptr);
  CHECK_FALSE(wired.view.has_battery());

  // A Power Source cluster whose feature map was not read (0): we do not know what it
  // describes, so we do not claim a battery.
  FakeEndpoint unknown(6, {kPowerSource});
  CHECK(plan_from_endpoint(unknown.view).attr_count == 0);
  CHECK_FALSE(unknown.view.has_battery());

  // A device with both features (a battery that can also run on mains) is a battery.
  FakeEndpoint both(7, {kPowerSource}, {},
                    kPowerSourceFeatureBattery | kPowerSourceFeatureWired);
  CHECK(both.view.has_battery());
  REQUIRE(find_attr(plan_from_endpoint(both.view), A::kBattery) != nullptr);
}

TEST_CASE("an endpoint with no cluster the hub models is skipped") {
  FakeEndpoint root(0, {0x001D /* Descriptor */, 0x001E /* Binding */, 0x001F /* AccessControl */});
  const auto p = plan_from_endpoint(root.view);
  CHECK_FALSE(p.known);
  CHECK(p.attr_count == 0);
}

TEST_CASE("a node's battery rides along with the measurements of the same entity") {
  // A sensor box with a temperature endpoint and a battery endpoint: one entity, both.
  FakeEndpoint temperature(1, {kTemperature}, {0x0302 /* Temperature Sensor */});
  FakeEndpoint battery(2, {kPowerSource}, {}, kPowerSourceFeatureBattery);
  const EndpointView endpoints[] = {temperature.view, battery.view};

  const NodePlan n = plan_node(endpoints, 2);
  CHECK(n.known);
  REQUIRE(n.entity_count == 1);
  const NodeEntity& sensor = n.entities[0];
  CHECK(sensor.device_type == DeviceType::Sensor);
  REQUIRE(sensor.attr_count == 2);

  const NodeAttr* b = find_node_attr(sensor, A::kBattery);
  REQUIRE(b != nullptr);
  CHECK(b->endpoint == 2);       // the battery lives on its own endpoint
  CHECK(b->cluster == kPowerSource);
  CHECK(b->path == 0x000C);      // BatPercentRemaining

  // The same box with a mains power source instead: no battery attribute at all.
  FakeEndpoint wired(2, {kPowerSource}, {}, kPowerSourceFeatureWired);
  const EndpointView wired_endpoints[] = {temperature.view, wired.view};
  const NodePlan w = plan_node(wired_endpoints, 2);
  CHECK(w.known);
  REQUIRE(w.entity_count == 1);
  CHECK(find_node_attr(w.entities[0], A::kBattery) == nullptr);
}

TEST_CASE("one node: measurement endpoints merge into one entity, actuators stay separate") {
  // TIMMERFLOTTE: a temperature sensor endpoint and a humidity sensor endpoint in one box.
  FakeEndpoint temperature(1, {kTemperature}, {0x0302 /* Temperature Sensor */});
  FakeEndpoint humidity(2, {kHumidity}, {0x0307 /* Humidity Sensor */});
  FakeEndpoint root(0, {0x001D, 0x001E, 0x001F});
  const EndpointView endpoints[] = {root.view, temperature.view, humidity.view};

  const NodePlan n = plan_node(endpoints, 3);
  CHECK(n.known);
  REQUIRE(n.entity_count == 1);
  const NodeEntity& sensor = n.entities[0];
  CHECK(sensor.device_type == DeviceType::Sensor);
  REQUIRE(sensor.attr_count == 2);

  const NodeAttr* t = find_node_attr(sensor, A::kTemperature);
  REQUIRE(t != nullptr);
  CHECK(t->type == hubproto::ValueType::I16);
  CHECK(t->endpoint == 1);  // the path to read and subscribe
  CHECK(t->cluster == kTemperature);
  CHECK(t->path == 0x0000);

  const NodeAttr* h = find_node_attr(sensor, A::kHumidity);
  REQUIRE(h != nullptr);
  CHECK(h->type == hubproto::ValueType::U16);
  CHECK(h->endpoint == 2);
  CHECK(h->cluster == kHumidity);

  // Two on/off endpoints are two things to control, so they do not merge.
  FakeEndpoint left(1, {kOnOffCluster}, {0x0100});
  FakeEndpoint right(2, {kOnOffCluster}, {0x0100});
  const EndpointView gangs[] = {left.view, right.view};
  const NodePlan two = plan_node(gangs, 2);
  CHECK(two.known);
  REQUIRE(two.entity_count == 2);
  CHECK(two.entities[0].device_type == DeviceType::Light);
  CHECK(two.entities[0].attrs[0].endpoint == 1);
  CHECK(two.entities[1].attrs[0].endpoint == 2);

  // A node with nothing the hub models produces no entities at all.
  const EndpointView only_root[] = {root.view};
  CHECK_FALSE(plan_node(only_root, 1).known);
  CHECK(plan_node(nullptr, 0).known == false);
}

TEST_CASE("a thermostat's temperature keeps the thermostat path, not the sensor one") {
  // kTemperature appears twice in the table; the endpoint decides which row applies.
  FakeEndpoint thermostat(1, {kThermostat, kTemperature}, {0x0301});
  const NodePlan n = plan_node(&thermostat.view, 1);
  REQUIRE(n.entity_count == 1);
  CHECK(n.entities[0].device_type == DeviceType::Climate);
  const NodeAttr* t = find_node_attr(n.entities[0], A::kTemperature);
  REQUIRE(t != nullptr);
  CHECK(t->cluster == kThermostat);
  CHECK(t->endpoint == 1);
}

TEST_CASE("an app command becomes a Matter write or invoke") {
  SUBCASE("on/off is the OnOff command, not a write") {
    const WritePlan p = to_matter(A::kOnOff, Value::make_bool(true), 7);
    CHECK(p.ok());
    CHECK(p.kind == SendKind::kInvoke);
    CHECK(p.endpoint == 7);
    CHECK(p.cluster == kOnOffCluster);
    CHECK(p.id == kOnOffCommand);
    REQUIRE(p.field_count == 1);
    CHECK(p.fields[0].tag == 0);
    CHECK(p.fields[0].value.type == hubproto::ValueType::Bool);
    CHECK(p.fields[0].value.as_bool());
  }

  SUBCASE("brightness is MoveToLevelWithOnOff with the rest of the fields zeroed") {
    const WritePlan p = to_matter(A::kBrightness, Value::make_u8(128), 3);
    CHECK(p.ok());
    CHECK(p.kind == SendKind::kInvoke);
    CHECK(p.cluster == kLevelControl);
    CHECK(p.id == kMoveToLevelWithOnOff);
    REQUIRE(p.field_count == 4);
    CHECK(p.fields[0].value.as_u8() == 128);
    CHECK(p.fields[1].value.type == hubproto::ValueType::U16);
    CHECK(p.fields[1].value.as_u16() == 0);  // TransitionTime: immediately
    CHECK(p.fields[2].value.as_u8() == 0);   // OptionsMask
    CHECK(p.fields[3].value.as_u8() == 0);   // OptionsOverride
  }

  SUBCASE("colour temperature and the thermostat are plain writes") {
    const WritePlan ct = to_matter(A::kColorTemp, Value::make_u16(370), 2);
    CHECK(ct.kind == SendKind::kWrite);
    CHECK(ct.cluster == kColorControl);
    CHECK(ct.id == 0x0007);
    REQUIRE(ct.field_count == 1);
    CHECK(ct.fields[0].value.as_u16() == 370);

    // The setpoint crosses back to centi-degrees, the inverse of to_hub.
    const WritePlan sp = to_matter(A::kSetpoint, Value::make_i16(215), 1);
    CHECK(sp.kind == SendKind::kWrite);
    CHECK(sp.cluster == kThermostat);
    CHECK(sp.id == 0x0012);
    REQUIRE(sp.field_count == 1);
    CHECK(sp.fields[0].value.type == hubproto::ValueType::I16);
    CHECK(sp.fields[0].value.as_i16() == 2150);

    const WritePlan mode = to_matter(A::kMode, Value::make_enum8(4), 1);
    CHECK(mode.kind == SendKind::kWrite);
    CHECK(mode.id == 0x001C);
    REQUIRE(mode.field_count == 1);
    CHECK(mode.fields[0].value.type == hubproto::ValueType::U8);  // an enum is a uint8 on the wire
    CHECK(mode.fields[0].value.as_u8() == 4);
  }

  SUBCASE("read-only attributes and out-of-range values produce nothing to send") {
    CHECK_FALSE(to_matter(A::kTemperature, Value::make_i16(215), 1).ok());
    CHECK_FALSE(to_matter(A::kHumidity, Value::make_u16(450), 1).ok());
    CHECK_FALSE(to_matter(A::kEvent, Value::make_u8(1), 1).ok());
    CHECK_FALSE(to_matter(A::kBrightness, Value::make_u8(255), 1).ok());
    CHECK_FALSE(to_matter(A::kMode, Value::make_enum8(2), 1).ok());
    // A value of the wrong type is a protocol error, not something to send.
    CHECK_FALSE(to_matter(A::kOnOff, Value::make_u8(1), 1).ok());
    CHECK_FALSE(to_matter(A::kBrightness, Value::make_bool(true), 1).ok());
  }
}

TEST_CASE("Matter values become hub values, unit conversions included") {
  Value v{};

  SUBCASE("booleans") {
    CHECK(to_hub(A::kOnOff, as_bool(true), v));
    CHECK(v.type == hubproto::ValueType::Bool);
    CHECK(v.as_bool());
    CHECK(to_hub(A::kOnOff, as_bool(false), v));
    CHECK_FALSE(v.as_bool());
    CHECK(to_hub(A::kOccupied, as_bool(true), v));
    CHECK(v.as_bool());
    CHECK(to_hub(A::kContact, as_bool(true), v));
    CHECK(v.as_bool());
  }

  SUBCASE("temperature: 0.01 °C in, 0.1 °C out, rounded") {
    CHECK(to_hub(A::kTemperature, as_signed(2150), v));
    CHECK(v.type == hubproto::ValueType::I16);
    CHECK(v.as_i16() == 215);
    CHECK(to_hub(A::kTemperature, as_signed(2155), v));
    CHECK(v.as_i16() == 216);
    CHECK(to_hub(A::kTemperature, as_signed(-55), v));
    CHECK(v.as_i16() == -6);
    // 0x8000 is the device's "invalid" marker.
    CHECK_FALSE(to_hub(A::kTemperature, as_signed(INT16_MIN), v));
  }

  SUBCASE("humidity: 0.01 % in, 0.1 % out") {
    CHECK(to_hub(A::kHumidity, as_unsigned(4567), v));
    CHECK(v.type == hubproto::ValueType::U16);
    CHECK(v.as_u16() == 457);
    CHECK(to_hub(A::kHumidity, as_unsigned(10000), v));
    CHECK(v.as_u16() == 1000);
    CHECK_FALSE(to_hub(A::kHumidity, as_unsigned(10001), v));
    CHECK_FALSE(to_hub(A::kHumidity, as_unsigned(0xFFFF), v));
  }

  SUBCASE("illuminance: log scale in, lux out") {
    CHECK(to_hub(A::kIlluminance, as_unsigned(0), v));
    CHECK(v.as_u16() == 0);
    CHECK(to_hub(A::kIlluminance, as_unsigned(1), v));
    CHECK(v.as_u16() == 1);
    CHECK_FALSE(to_hub(A::kIlluminance, as_unsigned(0xFFFF), v));
  }

  SUBCASE("brightness and colour temperature are passed through") {
    CHECK(to_hub(A::kBrightness, as_unsigned(128), v));
    CHECK(v.type == hubproto::ValueType::U8);
    CHECK(v.as_u8() == 128);
    CHECK_FALSE(to_hub(A::kBrightness, as_unsigned(255), v));  // ZCL "invalid"
    CHECK(to_hub(A::kColorTemp, as_unsigned(370), v));
    CHECK(v.type == hubproto::ValueType::U16);
    CHECK(v.as_u16() == 370);
  }

  SUBCASE("battery: half-percent in, percent out") {
    CHECK(to_hub(A::kBattery, as_unsigned(200), v));
    CHECK(v.as_u8() == 100);
    CHECK(to_hub(A::kBattery, as_unsigned(1), v));
    CHECK(v.as_u8() == 1);
    CHECK_FALSE(to_hub(A::kBattery, as_unsigned(255), v));  // 0xFF = unknown
  }

  SUBCASE("thermostat setpoint and mode") {
    CHECK(to_hub(A::kSetpoint, as_signed(2100), v));
    CHECK(v.as_i16() == 210);
    CHECK(to_hub(A::kMode, as_unsigned(4 /* Heat */), v));
    CHECK(v.type == hubproto::ValueType::Enum8);
    CHECK(v.as_enum8() == 4);
    CHECK_FALSE(to_hub(A::kMode, as_unsigned(2), v));  // not a mode we model
  }

  SUBCASE("an attribute the hub does not model is rejected") {
    CHECK_FALSE(to_hub(A::kPowerW, as_unsigned(12), v));
    CHECK_FALSE(to_hub(A::kEvent, as_unsigned(1), v));
  }
}

// ---- what to do with a node the hub could not read ---------------------------------------
//
// The bridge reads a Matter node's descriptor when the device joins and again on
// every boot. The second read can fail — the device is asleep, out of range,
// mid-reboot — and the hub's registry is cleared for every chip that starts a
// fresh declaration cycle.
//
// What happens to the node then decides whether the sensor is still in the app
// or gone for good.

TEST_CASE("a node that has just joined is released; a node that was there is kept") {
  using core::matter::NodeVerdict;
  using core::matter::verdict_for;

  // A device that has just joined: it can be released. The person removes it
  // from the app if they want it gone.
  CHECK(verdict_for(/*attempt=*/true, /*has_known_entities=*/false) == NodeVerdict::kForget);
  CHECK(verdict_for(/*attempt=*/true, /*has_known_entities=*/true) == NodeVerdict::kForget);

  // A node that was already there and worked before: keep it, so it comes back
  // when the device answers. Forget it and the sensor is gone for good.
  CHECK(verdict_for(/*attempt=*/false, /*has_known_entities=*/true) == NodeVerdict::kKeep);

  // Nothing to re-declare: keeping the slot would leave an empty reservation.
  CHECK(verdict_for(/*attempt=*/false, /*has_known_entities=*/false) == NodeVerdict::kForget);
}

// ---- which reading is this? ---------------------------------------------------------------
//
// A Matter attribute report says where the reading came from — endpoint, cluster, attribute —
// and nothing else. The hub's entity is a merge of several Matter endpoints (TIMMERFLOTTE is
// a temperature endpoint plus a humidity endpoint, one card in the app), so the path is the
// only thing that says which attribute of which entity a reading belongs to.
//
// Getting this wrong is quiet and bad: the temperature arrives as the humidity, or a reading
// for an attribute nobody subscribed to lands on the wrong entity.

TEST_CASE("a report is matched to the attribute and the entity it belongs to") {
  // TIMMERFLOTTE: a temperature sensor endpoint and a humidity sensor endpoint in one box.
  FakeEndpoint temperature(1, {kTemperature}, {0x0302 /* Temperature Sensor */});
  FakeEndpoint humidity(2, {kHumidity}, {0x0307 /* Humidity Sensor */});
  const EndpointView endpoints[] = {temperature.view, humidity.view};
  const NodePlan n = plan_node(endpoints, 2);
  REQUIRE(n.known);
  REQUIRE(n.entity_count == 1);

  // The firmware knows the hub's entity id for the node's entity; the plan does not.
  EntityWithId entities[1] = {};
  entities[0].id = 0x0301;
  entities[0].attr_count = n.entities[0].attr_count;
  for (std::uint8_t i = 0; i < n.entities[0].attr_count; ++i) {
    entities[0].attrs[i] = n.entities[0].attrs[i];
  }

  // The temperature report: endpoint 1, the Temperature cluster, MeasuredValue.
  const ReportMatch t = match_report(entities, 1, 1, kTemperature, 0x0000);
  CHECK(t.found);
  CHECK(t.attr == A::kTemperature);
  CHECK(t.entity_id == 0x0301);

  // The humidity report: endpoint 2, the Humidity cluster. Same entity, other attribute.
  const ReportMatch h = match_report(entities, 1, 2, kHumidity, 0x0000);
  CHECK(h.found);
  CHECK(h.attr == A::kHumidity);
  CHECK(h.entity_id == 0x0301);

  // A path nobody subscribed to: no match, and nothing is published.
  const ReportMatch unknown = match_report(entities, 1, 9, kTemperature, 0x0000);
  CHECK_FALSE(unknown.found);

  // The right endpoint but the wrong cluster is a different path.
  CHECK_FALSE(match_report(entities, 1, 1, kHumidity, 0x0000).found);
  // The right cluster but the wrong attribute id is a different path too.
  CHECK_FALSE(match_report(entities, 1, 1, kTemperature, 0x0001).found);

  // No entities at all: nothing matches, and nothing crashes.
  CHECK_FALSE(match_report(nullptr, 0, 1, kTemperature, 0x0000).found);
}

TEST_CASE("a report is matched to the right entity when a node has several") {
  // Two on/off endpoints are two things to control, so they do not merge.
  FakeEndpoint left(1, {kOnOffCluster}, {0x0100});
  FakeEndpoint right(2, {kOnOffCluster}, {0x0100});
  const EndpointView gangs[] = {left.view, right.view};
  const NodePlan n = plan_node(gangs, 2);
  REQUIRE(n.entity_count == 2);

  EntityWithId entities[2] = {};
  entities[0].id = 0x0301;
  entities[1].id = 0x0302;
  for (std::uint8_t e = 0; e < n.entity_count; ++e) {
    entities[e].attr_count = n.entities[e].attr_count;
    for (std::uint8_t a = 0; a < n.entities[e].attr_count; ++a) {
      entities[e].attrs[a] = n.entities[e].attrs[a];
    }
  }

  // The on/off of the left gang is the left entity, not the right one.
  const ReportMatch l = match_report(entities, 2, 1, kOnOffCluster, 0x0000);
  CHECK(l.found);
  CHECK(l.entity_id == 0x0301);
  CHECK(l.attr == A::kOnOff);

  const ReportMatch r = match_report(entities, 2, 2, kOnOffCluster, 0x0000);
  CHECK(r.found);
  CHECK(r.entity_id == 0x0302);
}
