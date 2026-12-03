// RadioCoordinator: the brain side of the declaration lifecycle (SPEC §4.4).
//
// Subscribes to a Bus and drives QUERY -> DECLARE -> DECLARE_END:
//   - on HELLO(chip): clear that chip's entities and send QUERY (a HELLO always
//     starts a fresh declaration cycle; this also covers boot_id resync, since a
//     reboot re-sends HELLO with a new boot_id).
//   - on DECLARE:     add/update the entity in the registry.
//   - on DECLARE_END: mark the chip's declaration complete.
//
// Templated on the registry type to avoid virtual dispatch; radio-free.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/bus.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"
#include "hubproto/version.hpp"

namespace core {

template <typename Registry, std::size_t MaxChips = 16>
class RadioCoordinator {
 public:
  RadioCoordinator(Bus& bus, Registry& reg) noexcept : bus_(bus), reg_(reg) {
    bus_.subscribe(&RadioCoordinator::on_msg, this);
  }

  // True once the chip has completed a DECLARE cycle (DECLARE_END seen) and has
  // not since re-announced with a new HELLO.
  bool chip_ready(std::uint8_t chip_id) const noexcept;

  // True once a HELLO from the chip has been seen.
  bool chip_known(std::uint8_t chip_id) const noexcept;

  // The boot counter of the chip — it changes when the chip reboots, which is
  // how the hub notices that the chip lost everything it had in RAM (and, for
  // the co-processor, that it restored its endpoints from NVS and has to be
  // told again what the entities are called). 0: the chip is not known.
  std::uint8_t boot_id_of(std::uint8_t chip_id) const noexcept;

  // ---- "this entity is gone" -----------------------------------------------------------------
  //
  // The coordinator drops a chip's entities when a declaration cycle starts (a
  // HELLO, or a boot_id change). The clients show that list, so they have to
  // hear about it: without this the device stays on the screen with its last
  // value, and the person believes it is still there.
  //
  // The callback gets the entity ids that were dropped, one after another. It
  // runs on the task that delivered the message.
  using RemovedFn = void (*)(void* ctx, std::uint16_t entity_id) noexcept;

  // Register the "an entity is gone" callback. Returns false if the table is full.
  bool on_removed(RemovedFn fn, void* ctx) noexcept {
    if (fn == nullptr || removed_count_ >= kMaxRemovedSubs) return false;
    removed_subs_[removed_count_++] = {fn, ctx};
    return true;
  }

 private:
  struct ChipState {
    std::uint8_t chip_id;
    std::uint8_t boot_id;
    bool in_use;
    bool ready;
  };

  static void on_msg(void* ctx, const hubproto::Header& h,
                     const std::uint8_t* payload, std::size_t len) noexcept {
    static_cast<RadioCoordinator*>(ctx)->handle(h, payload, len);
  }

  void handle(const hubproto::Header& h, const std::uint8_t* payload,
              std::size_t len) noexcept;
  void send_query(std::uint8_t chip_id) noexcept;
  const ChipState* find_chip(std::uint8_t chip_id) const noexcept;
  ChipState* get_or_add(std::uint8_t chip_id) noexcept;

  // Drop the chip's entities and tell the clients about each of them.
  void clear_chip(std::uint8_t chip_id) noexcept;

  Bus& bus_;
  Registry& reg_;
  ChipState chips_[MaxChips] = {};

  struct RemovedSub {
    RemovedFn fn = nullptr;
    void* ctx = nullptr;
  };
  static constexpr int kMaxRemovedSubs = 2;
  RemovedSub removed_subs_[kMaxRemovedSubs] = {};
  int removed_count_ = 0;
};

// ---- implementation -------------------------------------------------------

template <typename Registry, std::size_t MaxChips>
auto RadioCoordinator<Registry, MaxChips>::find_chip(std::uint8_t chip_id)
    const noexcept -> const ChipState* {
  for (const auto& c : chips_) {
    if (c.in_use && c.chip_id == chip_id) return &c;
  }
  return nullptr;
}

template <typename Registry, std::size_t MaxChips>
auto RadioCoordinator<Registry, MaxChips>::get_or_add(std::uint8_t chip_id) noexcept
    -> ChipState* {
  for (auto& c : chips_) {
    if (c.in_use && c.chip_id == chip_id) return &c;
  }
  for (auto& c : chips_) {
    if (!c.in_use) {
      c.in_use = true;
      c.chip_id = chip_id;
      c.boot_id = 0;
      c.ready = false;
      return &c;
    }
  }
  return nullptr;
}

template <typename Registry, std::size_t MaxChips>
bool RadioCoordinator<Registry, MaxChips>::chip_ready(std::uint8_t chip_id)
    const noexcept {
  const ChipState* c = find_chip(chip_id);
  return c != nullptr && c->ready;
}

template <typename Registry, std::size_t MaxChips>
bool RadioCoordinator<Registry, MaxChips>::chip_known(std::uint8_t chip_id)
    const noexcept {
  return find_chip(chip_id) != nullptr;
}

template <typename Registry, std::size_t MaxChips>
std::uint8_t RadioCoordinator<Registry, MaxChips>::boot_id_of(std::uint8_t chip_id)
    const noexcept {
  const ChipState* c = find_chip(chip_id);
  return c != nullptr ? c->boot_id : 0;
}

template <typename Registry, std::size_t MaxChips>
void RadioCoordinator<Registry, MaxChips>::send_query(std::uint8_t chip_id) noexcept {
  hubproto::Header q{};
  q.version = hubproto::kProtocolVersion;
  q.type = hubproto::MsgType::Query;
  q.chip_id = chip_id;
  q.boot_id = 0;
  q.seq = 0;
  q.entity_id = hubproto::kSelfEntityId;
  bus_.publish(q, nullptr, 0);
}

template <typename Registry, std::size_t MaxChips>
void RadioCoordinator<Registry, MaxChips>::handle(const hubproto::Header& h,
                                                  const std::uint8_t* payload,
                                                  std::size_t len) noexcept {
  const std::uint8_t chip = h.chip_id;
  // Plugin pseudo-chips (PluginManager::kChipBase = 0xC0 and up) live inside
  // the hub — they have no boot_id lifecycle to track and their entities are
  // not managed by this coordinator. Treating a plugin's COMMAND loopback as
  // a new chip would clear its entities. See §5.2 of the plugin runtime design.
  if (chip >= 0xC0) return;

  const ChipState* existing = find_chip(chip);

  // An unknown chip (e.g. after a brain reboot), or a chip whose boot_id
  // changed (a reboot, watchdog reset or OTA — SPEC §4.2), invalidates any
  // prior declarations: drop them and re-query. boot_id is the resync primitive,
  // so this triggers on ANY message, not just HELLO.
  if (existing == nullptr || existing->boot_id != h.boot_id) {
    ChipState* c = get_or_add(chip);
    if (c == nullptr) return;  // chip table full
    c->boot_id = h.boot_id;
    c->ready = false;
    clear_chip(chip);
    send_query(chip);
    return;
  }

  // Known chip, unchanged boot_id.
  switch (h.type) {
    case hubproto::MsgType::Hello: {
      ChipState* c = get_or_add(chip);
      c->ready = false;
      clear_chip(chip);  // a HELLO always starts a fresh cycle
      send_query(chip);
      break;
    }
    case hubproto::MsgType::Declare: {
      hubproto::DeclareView view{};
      if (hubproto::decode_declare(payload, len, view)) {
        reg_.declare(chip, view);
      }
      break;
    }
    case hubproto::MsgType::DeclareEnd: {
      ChipState* c = get_or_add(chip);
      c->ready = true;
      break;
    }
    case hubproto::MsgType::Undeclare: {
      // One entity left (a device was removed), not the whole chip: drop just it, and
      // only when the chip that says so owns it. Zigbee re-announces with HELLO after a
      // leave, but a pseudo-chip (the Matter nodes the brain commissions itself) has no
      // coordinator to re-query — clearing the chip would take its other devices with it.
      const auto* e = reg_.find(h.entity_id);
      if (e != nullptr && e->chip_id == chip) reg_.undeclare(h.entity_id);
      break;
    }
    default:
      break;  // STATE/COMMAND/CMD_ACK/HEARTBEAT need no coordinator action
  }
}

// Drop the chip's entities and tell the clients about each of them.
//
// The registry's own clear_chip() does not say *which* entities went: it only
// counts them. The clients need the ids — a device that is dropped has to leave
// their list, or it stays on the screen with its last value and the person
// believes it is still there.
template <typename Registry, std::size_t MaxChips>
void RadioCoordinator<Registry, MaxChips>::clear_chip(std::uint8_t chip_id) noexcept {
  // The ids first: clear_chip() empties the slots, so they have to be read
  // before. The registry knows how many entities it holds, and entity_at()
  // walks the live ones.
  //
  // The buffer is as big as the registry can get (the coordinator does not know
  // that number, so it asks the registry how many entities it may have).
  std::uint16_t gone[Registry::kMaxEntities];
  std::size_t count = 0;
  const std::size_t total = reg_.size();
  for (std::size_t i = 0; i < total && count < Registry::kMaxEntities; ++i) {
    const auto* e = reg_.entity_at(i);
    if (e == nullptr || e->chip_id != chip_id) continue;
    gone[count++] = e->entity_id;
  }
  reg_.clear_chip(chip_id);
  for (std::size_t i = 0; i < count; ++i) {
    for (int s = 0; s < removed_count_; ++s) {
      removed_subs_[s].fn(removed_subs_[s].ctx, gone[i]);
    }
  }
}

}  // namespace core
