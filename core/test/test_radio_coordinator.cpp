#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "core/entity_registry.hpp"
#include "core/in_memory_link.hpp"
#include "core/radio_coordinator.hpp"
#include "core/uart_transport.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"
#include "hubproto/version.hpp"

using core::EntityRegistry;
using core::InMemoryLink;
using core::UartTransport;
using hubproto::AttrDecl;
using hubproto::DeviceType;
using hubproto::Header;
using hubproto::MsgType;
using hubproto::ValueType;

namespace {

using Registry = EntityRegistry<>;

Header mk(MsgType type, std::uint8_t chip_id, std::uint8_t boot_id) {
  Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = type;
  h.chip_id = chip_id;
  h.boot_id = boot_id;
  h.seq = 0;
  h.entity_id = hubproto::kSelfEntityId;
  return h;
}

// Records inbound messages the "chip" side sees (e.g. QUERY from the brain).
struct Capture {
  int count = 0;
  Header last{};
  static void on(void* ctx, const Header& h, const std::uint8_t*, std::size_t) {
    auto* c = static_cast<Capture*>(ctx);
    ++c->count;
    c->last = h;
  }
};

const std::array<AttrDecl, 2> kLight{{
    {0x01, ValueType::Bool, 0x07},
    {0x02, ValueType::U8, 0x07},
}};
const std::array<AttrDecl, 1> kSwitch{{{0x01, ValueType::Bool, 0x07}}};
// A Matter device the hub itself commissioned: temperature, humidity, battery.
const std::array<AttrDecl, 3> kSensor{{
    {0x10, ValueType::I16, 0x05},
    {0x11, ValueType::U16, 0x05},
    {0x12, ValueType::U8, 0x05},
}};

// Publish a DECLARE for one entity from the chip side.
void publish_declare(UartTransport& chip, std::uint8_t chip_id,
                     std::uint16_t entity_id, DeviceType dt,
                     const AttrDecl* attrs, std::uint8_t count) {
  std::array<std::uint8_t, 64> buf{};
  auto r = hubproto::encode_declare(entity_id, dt, attrs, count, nullptr, buf.data(),
                                    buf.size());
  REQUIRE(r.ok);
  chip.publish(mk(MsgType::Declare, chip_id, 1), buf.data(), r.len);
}

}  // namespace

TEST_CASE("HELLO triggers a QUERY back to the chip") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);

  REQUIRE(at_chip.count == 1);
  CHECK(at_chip.last.type == MsgType::Query);
  CHECK(at_chip.last.chip_id == 0x01);
  CHECK(coord.chip_known(0x01));
  CHECK_FALSE(coord.chip_ready(0x01));
  // The boot counter is what tells the hub that the chip rebooted and lost
  // what it had in RAM (the co-processor restores its endpoints from NVS and
  // has to be told the entities' names again).
  CHECK(coord.boot_id_of(0x01) == 1);
  CHECK(coord.boot_id_of(0x02) == 0);  // a chip we never heard from
}

TEST_CASE("a chip that reboots gets a new boot counter") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x02, 7), nullptr, 0);
  CHECK(coord.boot_id_of(0x02) == 7);

  // The chip reboots: it says hello again with a new boot counter.
  chip.publish(mk(MsgType::Hello, 0x02, 8), nullptr, 0);
  CHECK(coord.boot_id_of(0x02) == 8);
}

TEST_CASE("DECLARE cycle populates the registry and marks the chip ready") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  publish_declare(chip, 0x01, 0x0020, DeviceType::Switch, kSwitch.data(), 1);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);

  CHECK(reg.size() == 2);
  const auto* light = reg.find(0x0010);
  REQUIRE(light != nullptr);
  CHECK(light->device_type == DeviceType::Light);
  CHECK(light->chip_id == 0x01);
  CHECK(reg.find(0x0020)->device_type == DeviceType::Switch);
  CHECK(coord.chip_ready(0x01));
}

TEST_CASE("a new boot_id resyncs: entities cleared and re-queried") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);
  REQUIRE(reg.size() == 1);
  REQUIRE(coord.chip_ready(0x01));

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  // Chip reboots and re-announces with a new boot_id.
  chip.publish(mk(MsgType::Hello, 0x01, 2), nullptr, 0);

  CHECK(reg.size() == 0);                 // stale entities dropped
  CHECK_FALSE(coord.chip_ready(0x01));    // back to declaring
  REQUIRE(at_chip.count == 1);
  CHECK(at_chip.last.type == MsgType::Query);
}

TEST_CASE("an unknown chip is queried on any message (brain reboot)") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  // The chip was already running; the brain just booted and sees a HEARTBEAT.
  chip.publish(mk(MsgType::Heartbeat, 0x01, 5), nullptr, 0);

  REQUIRE(at_chip.count == 1);
  CHECK(at_chip.last.type == MsgType::Query);
  CHECK(coord.chip_known(0x01));
}

TEST_CASE("a changed boot_id on a HEARTBEAT resyncs (self-healing)") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);
  REQUIRE(reg.size() == 1);
  REQUIRE(coord.chip_ready(0x01));

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  // Chip rebooted (new boot_id) but we notice via a HEARTBEAT, not a fresh HELLO.
  chip.publish(mk(MsgType::Heartbeat, 0x01, 2), nullptr, 0);

  CHECK(reg.size() == 0);
  CHECK_FALSE(coord.chip_ready(0x01));
  REQUIRE(at_chip.count == 1);
  CHECK(at_chip.last.type == MsgType::Query);
}

TEST_CASE("a HEARTBEAT with an unchanged boot_id does not disturb the registry") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);
  REQUIRE(reg.size() == 1);

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  chip.publish(mk(MsgType::Heartbeat, 0x01, 1), nullptr, 0);  // same boot_id

  CHECK(reg.size() == 1);
  CHECK(coord.chip_ready(0x01));
  CHECK(at_chip.count == 0);  // no spurious QUERY
}

TEST_CASE("resync clears only the rebooting chip's entities") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);

  chip.publish(mk(MsgType::Hello, 0x02, 1), nullptr, 0);
  publish_declare(chip, 0x02, 0x0020, DeviceType::Switch, kSwitch.data(), 1);
  chip.publish(mk(MsgType::DeclareEnd, 0x02, 1), nullptr, 0);
  REQUIRE(reg.size() == 2);

  chip.publish(mk(MsgType::Hello, 0x01, 2), nullptr, 0);  // only chip 1 reboots
  CHECK(reg.size() == 1);
  CHECK(reg.find(0x0010) == nullptr);
  CHECK(reg.find(0x0020) != nullptr);
}

// The Matter pseudo-chip (0x03): the Matter devices the hub itself
// commissioned have no UART of their own — their frames come from the bridge
// in the brain's own process, but they reach the core the same way.
//
// The core learns a chip from its first message and starts a declaration
// cycle (a QUERY); the DECLARE that arrives in the same breath is dropped.
// A chip that says HELLO first (as every real chip does) keeps its DECLARE —
// that is why the pseudo-chip announces itself before it declares.

TEST_CASE("the first DECLARE of an unknown chip is dropped: the core asks it to declare again") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  // No HELLO: the DECLARE is the first thing the core sees from this chip.
  publish_declare(chip, 0x03, 0x0300, DeviceType::Sensor, kSensor.data(), 3);

  CHECK(reg.size() == 0);   // dropped: the core starts a fresh cycle instead
  REQUIRE(at_chip.count == 1);
  CHECK(at_chip.last.type == MsgType::Query);
  CHECK(at_chip.last.chip_id == 0x03);
}

TEST_CASE("a chip that announces itself with HELLO keeps its DECLARE") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  chip.publish(mk(MsgType::Hello, 0x03, 1), nullptr, 0);
  publish_declare(chip, 0x03, 0x0300, DeviceType::Sensor, kSensor.data(), 3);
  chip.publish(mk(MsgType::DeclareEnd, 0x03, 1), nullptr, 0);

  REQUIRE(reg.size() == 1);
  const auto* e = reg.find(0x0300);
  REQUIRE(e != nullptr);
  CHECK(e->chip_id == 0x03);
  CHECK(e->device_type == DeviceType::Sensor);
  CHECK(e->attr_count == 3);
  CHECK(coord.chip_ready(0x03));
  REQUIRE(at_chip.count == 1);   // the QUERY of the HELLO, nothing else
  CHECK(at_chip.last.type == MsgType::Query);
}

TEST_CASE("the pseudo-chip's DECLARE survives the QUERY it triggers") {
  // The core drops the first DECLARE of an unknown chip and asks it again.
  // The chip that answers the QUERY with its declarations is taken in — this
  // is the round trip the Matter bridge relies on when it re-declares.
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Capture at_chip;
  chip.subscribe(&Capture::on, &at_chip);

  publish_declare(chip, 0x03, 0x0300, DeviceType::Sensor, kSensor.data(), 3);
  REQUIRE(at_chip.count == 1);
  CHECK(at_chip.last.type == MsgType::Query);

  // The chip answers the QUERY (this is what the bridge's republish() does).
  publish_declare(chip, 0x03, 0x0300, DeviceType::Sensor, kSensor.data(), 3);
  chip.publish(mk(MsgType::DeclareEnd, 0x03, 1), nullptr, 0);

  REQUIRE(reg.size() == 1);
  CHECK(reg.find(0x0300) != nullptr);
  CHECK(reg.find(0x0300)->chip_id == 0x03);
}

// UNDECLARE names one entity that left (a device was removed). Zigbee re-announces
// with HELLO after a leave, but the Matter pseudo-chip has no coordinator to
// re-query — clearing the chip would take its other devices with it, so the core
// drops just the named entity, and only when the chip that says so owns it.

TEST_CASE("UNDECLARE drops just the entity the owning chip names") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);

  chip.publish(mk(MsgType::Hello, 0x03, 1), nullptr, 0);
  publish_declare(chip, 0x03, 0x0300, DeviceType::Sensor, kSensor.data(), 3);
  publish_declare(chip, 0x03, 0x0301, DeviceType::Sensor, kSensor.data(), 3);
  chip.publish(mk(MsgType::DeclareEnd, 0x03, 1), nullptr, 0);
  REQUIRE(reg.size() == 3);

  Header u = mk(MsgType::Undeclare, 0x03, 1);
  u.entity_id = 0x0300;
  chip.publish(u, nullptr, 0);

  CHECK(reg.find(0x0300) == nullptr);   // the one that left
  CHECK(reg.find(0x0301) != nullptr);   // its sibling stays
  CHECK(reg.find(0x0010) != nullptr);   // another chip is untouched
  CHECK(coord.chip_ready(0x03));        // not a chip-wide resync
}

TEST_CASE("UNDECLARE from a chip that does not own the entity is ignored") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  chip.publish(mk(MsgType::Hello, 0x03, 1), nullptr, 0);
  publish_declare(chip, 0x03, 0x0300, DeviceType::Sensor, kSensor.data(), 3);
  chip.publish(mk(MsgType::DeclareEnd, 0x03, 1), nullptr, 0);
  REQUIRE(reg.size() == 1);

  // chip 1 claims the Matter device's entity id; chip 1 does not own it.
  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  Header u = mk(MsgType::Undeclare, 0x01, 1);
  u.entity_id = 0x0300;
  chip.publish(u, nullptr, 0);
  CHECK(reg.find(0x0300) != nullptr);

  // An unknown id is harmless too.
  u.entity_id = 0x0FFF;
  chip.publish(u, nullptr, 0);
  CHECK(reg.size() == 1);
}

// ---- "the entity is gone" -----------------------------------------------------------------
//
// A chip that starts a fresh declaration cycle drops its entities from the
// registry. The clients show the list of devices, so they have to hear about the
// ones that went — otherwise the device stays on the screen with its last value
// and the person believes it is still there.

namespace {

// Records the entity ids that were reported as gone.
struct Gone {
  std::vector<std::uint16_t> ids;
  static void on(void* ctx, std::uint16_t entity_id) noexcept {
    static_cast<Gone*>(ctx)->ids.push_back(entity_id);
  }
};

}  // namespace

TEST_CASE("a fresh declaration cycle reports the entities it dropped") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Gone gone;
  REQUIRE(coord.on_removed(&Gone::on, &gone));

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  publish_declare(chip, 0x01, 0x0020, DeviceType::Switch, kSwitch.data(), 1);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);
  REQUIRE(reg.size() == 2);
  CHECK(gone.ids.empty());

  // The chip announces itself again: a fresh cycle, the entities are dropped.
  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);

  CHECK(reg.size() == 0);
  REQUIRE(gone.ids.size() == 2);
  CHECK(std::find(gone.ids.begin(), gone.ids.end(), 0x0010) != gone.ids.end());
  CHECK(std::find(gone.ids.begin(), gone.ids.end(), 0x0020) != gone.ids.end());
}

TEST_CASE("a reboot reports the entities it dropped, and only that chip's") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Gone gone;
  coord.on_removed(&Gone::on, &gone);

  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);
  chip.publish(mk(MsgType::Hello, 0x03, 1), nullptr, 0);
  publish_declare(chip, 0x03, 0x0300, DeviceType::Sensor, kSensor.data(), 3);
  chip.publish(mk(MsgType::DeclareEnd, 0x03, 1), nullptr, 0);
  REQUIRE(reg.size() == 2);
  gone.ids.clear();

  // The Zigbee chip reboots (new boot_id): only its own entities go.
  chip.publish(mk(MsgType::Heartbeat, 0x01, 2), nullptr, 0);

  REQUIRE(gone.ids.size() == 1);
  CHECK(gone.ids[0] == 0x0010);
  CHECK(reg.find(0x0300) != nullptr);  // the Matter device is untouched
}

TEST_CASE("a chip that drops nothing reports nothing") {
  InMemoryLink la, lb;
  InMemoryLink::connect(la, lb);
  UartTransport brain(la);
  UartTransport chip(lb);
  Registry reg;
  core::RadioCoordinator<Registry> coord(brain, reg);

  Gone gone;
  coord.on_removed(&Gone::on, &gone);

  // A chip that was never heard from: nothing to drop.
  chip.publish(mk(MsgType::Heartbeat, 0x01, 1), nullptr, 0);
  CHECK(gone.ids.empty());

  // A HEARTBEAT with the same boot_id does not disturb anything either.
  chip.publish(mk(MsgType::Hello, 0x01, 1), nullptr, 0);
  publish_declare(chip, 0x01, 0x0010, DeviceType::Light, kLight.data(), 2);
  chip.publish(mk(MsgType::DeclareEnd, 0x01, 1), nullptr, 0);
  gone.ids.clear();
  chip.publish(mk(MsgType::Heartbeat, 0x01, 1), nullptr, 0);
  CHECK(gone.ids.empty());
  CHECK(reg.size() == 1);
}
