#include <doctest/doctest.h>

#include <cstdint>
#include <vector>

#include "core/chip_monitor.hpp"
#include "core/chip_reset_policy.hpp"
#include "core/in_memory_link.hpp"
#include "core/uart_transport.hpp"
#include "hubproto/message.hpp"
#include "hubproto/version.hpp"

using core::ChipMonitor;
using core::ChipResetPolicy;
using core::InMemoryLink;
using core::UartTransport;
using hubproto::Header;
using hubproto::MsgType;

namespace {

struct Clock {
  std::uint32_t t = 0;
  static std::uint32_t now(void* c) { return static_cast<Clock*>(c)->t; }
};

struct Ev {
  std::uint8_t chip;
  ChipResetPolicy::Event ev;
  std::uint32_t value;
};

struct Rig {
  InMemoryLink la, lb;
  UartTransport brain{la}, chipbus{lb};
  Clock clock;
  ChipMonitor monitor{brain, &Clock::now, &clock};
  std::vector<std::uint8_t> resets;
  std::vector<Ev> events;
  bool allow_reset = true;
  bool reset_busy = false;

  Rig() { InMemoryLink::connect(la, lb); }

  void beat(std::uint8_t chip_id, std::uint8_t boot_id = 1) {
    Header h{};
    h.version = hubproto::kProtocolVersion;
    h.type = MsgType::Heartbeat;
    h.chip_id = chip_id;
    h.boot_id = boot_id;
    chipbus.publish(h, nullptr, 0);
  }

  static bool on_reset(void* ctx, std::uint8_t chip_id) {
    auto* r = static_cast<Rig*>(ctx);
    if (r->reset_busy) return false;
    r->resets.push_back(chip_id);
    return true;
  }

  static bool on_guard(void* ctx, std::uint8_t /*chip_id*/) {
    return static_cast<Rig*>(ctx)->allow_reset;
  }

  static void on_event(void* ctx, std::uint8_t chip_id, ChipResetPolicy::Event ev,
                       std::uint32_t val) {
    static_cast<Rig*>(ctx)->events.push_back({chip_id, ev, val});
  }

  void bind(ChipResetPolicy& p) {
    p.set_reset(&Rig::on_reset, this);
    p.set_guard(&Rig::on_guard, this);
    p.on_event(&Rig::on_event, this);
  }
};

}  // namespace

TEST_CASE("healthy chip is never reset; unregistered chip is ignored") {
  Rig r;
  ChipResetPolicy policy;
  r.bind(policy);
  policy.register_chip(0x01);

  r.beat(0x01);
  r.beat(0x02);  // not registered
  for (std::uint32_t t = 0; t <= 120000; t += 10000) {
    r.clock.t = t;
    r.beat(0x01);
    r.monitor.poll(t);
    policy.poll(r.monitor, t);
  }
  CHECK(r.resets.empty());
  CHECK(policy.stats(0x01) != nullptr);
  CHECK(policy.stats(0x01)->total_resets == 0);
  CHECK(policy.stats(0x02) == nullptr);
}

TEST_CASE("silent chip triggers auto-reset, backs off, gives up, and recovers on traffic") {
  Rig r;
  ChipResetPolicy::Config cfg;
  cfg.first_reset_after_ms = 40000;
  cfg.backoff_ms[0] = 60000;
  cfg.backoff_ms[1] = 120000;
  cfg.backoff_ms[2] = 300000;
  cfg.backoff_ms[3] = 300000;
  cfg.max_consecutive_resets = 3;

  ChipResetPolicy policy(cfg);
  r.bind(policy);
  policy.register_chip(0x01);

  r.clock.t = 1000;
  r.beat(0x01, 1);
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);

  // Silent at 21s, still before 40s threshold -> no reset yet.
  r.clock.t = 39000;
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  CHECK(r.resets.empty());

  // 40s after last_rx (1000 + 40000 = 41000) -> 1st auto-reset.
  r.clock.t = 41000;
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  REQUIRE(r.resets.size() == 1);
  CHECK(r.resets[0] == 0x01);
  REQUIRE(r.events.size() == 1);
  CHECK(r.events[0].ev == ChipResetPolicy::Event::AutoReset);
  CHECK(r.events[0].value == 1);

  // Backoff[0] = 60s -> no reset at +59s, 2nd reset at +60s.
  r.clock.t = 41000 + 59000;
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  CHECK(r.resets.size() == 1);

  r.clock.t = 41000 + 60000;
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  REQUIRE(r.resets.size() == 2);
  CHECK(r.events.back().ev == ChipResetPolicy::Event::AutoReset);
  CHECK(r.events.back().value == 2);

  // Backoff[1] = 120s -> 3rd reset at +120s.
  r.clock.t += 120000;
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  REQUIRE(r.resets.size() == 3);
  CHECK(r.events.back().value == 3);

  // Backoff[2] = 300s -> max_consecutive_resets (3) reached -> GaveUp, no 4th reset.
  r.clock.t += 300000;
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  CHECK(r.resets.size() == 3);
  CHECK(policy.stats(0x01)->gave_up);
  CHECK(r.events.back().ev == ChipResetPolicy::Event::GaveUp);
  CHECK(r.events.back().value == 3);

  // Further time passes -> stays silent without hammering.
  r.clock.t += 1000000;
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  CHECK(r.resets.size() == 3);

  // Chip finally speaks again -> clears consecutive_resets and gave_up.
  r.beat(0x01, 2);
  r.monitor.poll(r.clock.t);
  policy.poll(r.monitor, r.clock.t);
  CHECK_FALSE(policy.stats(0x01)->gave_up);
  CHECK(policy.stats(0x01)->consecutive_resets == 0);
  CHECK(policy.stats(0x01)->total_resets == 3);
}

TEST_CASE("chip never seen since boot is reset after startup_grace_ms") {
  Rig r;
  ChipResetPolicy::Config cfg;
  cfg.startup_grace_ms = 45000;
  ChipResetPolicy policy(cfg);
  r.bind(policy);
  policy.register_chip(0x02);

  r.clock.t = 5000;  // first poll establishes boot_ms = 5000
  policy.poll(r.monitor, r.clock.t);
  CHECK(r.resets.empty());

  r.clock.t = 49999;
  policy.poll(r.monitor, r.clock.t);
  CHECK(r.resets.empty());

  r.clock.t = 50000;
  policy.poll(r.monitor, r.clock.t);
  REQUIRE(r.resets.size() == 1);
  CHECK(r.resets[0] == 0x02);
}

TEST_CASE("guard blocks both auto and manual reset (e.g. during OTA)") {
  Rig r;
  ChipResetPolicy::Config cfg;
  cfg.startup_grace_ms = 10000;
  ChipResetPolicy policy(cfg);
  r.bind(policy);
  policy.register_chip(0x01);

  r.allow_reset = false;
  r.clock.t = 0;
  policy.poll(r.monitor, r.clock.t);
  r.clock.t = 20000;
  policy.poll(r.monitor, r.clock.t);
  CHECK(r.resets.empty());
  CHECK_FALSE(policy.trigger_manual(0x01, r.clock.t));
  CHECK(r.resets.empty());

  // Guard releases -> manual reset succeeds.
  r.allow_reset = true;
  CHECK(policy.trigger_manual(0x01, r.clock.t));
  REQUIRE(r.resets.size() == 1);
  CHECK(r.events.back().ev == ChipResetPolicy::Event::ManualReset);
  CHECK(r.events.back().value == 1);

  // Unregistered chip is refused even manually.
  CHECK_FALSE(policy.trigger_manual(0x03, r.clock.t));
}
