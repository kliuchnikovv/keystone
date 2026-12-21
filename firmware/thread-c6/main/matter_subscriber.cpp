// See matter_subscriber.hpp. This file is only compiled into the server image:
// the commissioner image already does the same job through commissioner.cpp
// while it is running.

#include "matter_subscriber.hpp"

#include "commissioner.hpp"  // kChipId, kBootId — the same identity in both images
#include "core/bus.hpp"
#include "core/matter_addr.hpp"
#include "core/matter_entity.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"
#include "matter_subscription.hpp"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <nvs.h>

#include <atomic>
#include <cstdint>
#include <cstring>

namespace matter_subscriber {

namespace {

constexpr const char* kTag = "matter_subscriber";

// The NVS schema must stay bit-identical with commissioner.cpp: both images
// read the same blobs, written by the commissioner image on NVS_COMMIT. Any
// drift here silently discards the saved table (magic mismatch or wrong
// length), and the server image boots with an empty node list — the same
// failure mode that the "the sensor vanished" cases describe. Keep these
// constants and the three structs below in lockstep with commissioner.cpp
// (`kNodesKey`, `SavedAttr`, `SavedEntity`, `SavedEntities`).
constexpr const char* kNvsNamespace = "matter";
constexpr const char* kNodesKey = "nodes";
constexpr std::uint32_t kNodesMagic = 0x4D54524EU;   // "MTRN"
constexpr const char* kEntitiesKey = "ents";
constexpr std::uint32_t kEntitiesMagic = 0x4D54454EU;  // "MTEN"
// The operational IPv6 of each commissioned device, written by the commissioner
// image after the CASE session comes up. See core/matter_addr.hpp — the schema
// is portable so the commissioner and this image read the exact same bytes.
constexpr const char* kAddrsKey = "addrs";

constexpr std::size_t kSlots = core::matter::kAddrSlots;
constexpr std::size_t kEntitiesPerNode = core::matter::kNodeEntities;
constexpr std::size_t kAttrsPerEntity = core::matter::kNodeEntityAttrs;
static_assert(kSlots == 4, "kSlots must match the commissioner's");

struct SavedAttr {
  std::uint8_t attr;
  std::uint8_t type;
  std::uint16_t endpoint;
  std::uint32_t cluster;
  std::uint32_t path;
};

struct SavedEntity {
  std::uint16_t id;
  std::uint8_t device_type;
  std::uint8_t attr_count;
  SavedAttr attrs[kAttrsPerEntity];
};

struct SavedNodes {
  std::uint32_t magic;
  std::uint64_t node_id[kSlots];
};

struct SavedEntities {
  std::uint32_t magic;
  std::uint8_t count[kSlots];
  SavedEntity ents[kSlots][kEntitiesPerNode];
};

// One attribute of an entity, with the Matter path it comes from. The path is
// what an incoming attribute report is matched against: a report says "node X,
// endpoint E, cluster C, attribute P" and nothing else, so without the path
// there is no way to tell which of the entity's attributes the reading is.
struct Attr {
  std::uint8_t id = 0;
  hubproto::ValueType type = hubproto::ValueType::U8;
  std::uint16_t endpoint = 0;
  std::uint32_t cluster = 0;
  std::uint32_t path = 0;
};

struct Entity {
  std::uint16_t id = 0;
  hubproto::DeviceType device_type = hubproto::DeviceType::Sensor;
  std::uint8_t attr_count = 0;
  Attr attrs[kAttrsPerEntity] = {};
};

struct Slot {
  bool used = false;
  std::uint64_t node_id = 0;
  std::uint8_t entity_count = 0;
  Entity entities[kEntitiesPerNode] = {};
  // The operational address the commissioner saw last — the key input Step 2
  // needs. `addr.used == false` means "no address yet" (either the device has
  // never been reached, or this image is reading an older NVS schema).
  core::matter::SavedAddr addr;
};

Slot g_slots[kSlots];
SemaphoreHandle_t g_mu = nullptr;
// Shared scratch buffer for NVS load/save (~1.6 KB) so neither `main` nor the
// UART RX task puts SavedEntities on its small FreeRTOS stack. Always accessed
// either before tasks start (load_from_nvs) or under g_mu (save_to_nvs_locked).
SavedEntities g_nvs_ents_buf{};

core::Bus* g_bus = nullptr;
// Heartbeat interval: the same 5 s every chip uses (chip_monitor's
// silent_after_ms is 20 s, 4 missed heartbeats). A shorter interval would
// waste UART; a longer one risks the brain declaring us silent too soon.
constexpr TickType_t kHeartbeatMs = 5000;

// The pseudo-chip exists only while there is at least one Matter device to
// show. When the last one is unpaired the chip must go quiet — and it must do
// so the same way it never appeared: no heartbeat, no answer to the brain's
// QUERY. Otherwise the brain sees a chip that announces nothing and keeps
// hearing from it, and calls it lost and back every minute (a "chip lost /
// chip resumed" flap in the event log for a chip that has no devices).
//
// The table is the only thing that knows: start() reads it before the chip
// exists, and unpair() empties it while the chip is running.
std::atomic<bool> g_quiet{true};

// Is there still at least one Matter device in the table?
bool table_has_devices() {
  if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
  bool any = false;
  for (std::size_t i = 0; i < kSlots && !any; ++i) {
    if (g_slots[i].used) any = true;
  }
  if (g_mu != nullptr) xSemaphoreGive(g_mu);
  return any;
}

std::atomic<bool> g_started{false};

hubproto::Header header(hubproto::MsgType type, std::uint16_t entity_id = 0) {
  hubproto::Header h{};
  h.type = type;
  h.chip_id = commissioner::kChipId;   // 0x03 — the Matter pseudo-chip
  h.boot_id = commissioner::kBootId;   // 1 — the same the commissioner used
  h.entity_id = entity_id;
  return h;
}

void load_from_nvs() {
  nvs_handle_t handle;
  if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) != ESP_OK) {
    ESP_LOGI(kTag, "no persisted Matter devices (the commissioner never ran)");
    return;
  }
  SavedNodes nodes{};
  std::size_t nodes_len = sizeof(nodes);
  const esp_err_t nerr = nvs_get_blob(handle, kNodesKey, &nodes, &nodes_len);
  std::memset(&g_nvs_ents_buf, 0, sizeof(g_nvs_ents_buf));
  std::size_t ents_len = sizeof(g_nvs_ents_buf);
  const esp_err_t eerr = nvs_get_blob(handle, kEntitiesKey, &g_nvs_ents_buf, &ents_len);
  // The operational-address table is optional: an older commissioner image did
  // not write it, and so the server image falls back to "value is null until
  // the device reports" (same as Step 1 before this patch).
  std::uint8_t addr_buf[core::matter::kSavedAddrsSize]{};
  std::size_t addr_len = sizeof(addr_buf);
  const esp_err_t aerr = nvs_get_blob(handle, kAddrsKey, addr_buf, &addr_len);
  nvs_close(handle);
  if (nerr != ESP_OK || nodes_len != sizeof(nodes) || nodes.magic != kNodesMagic) {
    ESP_LOGI(kTag, "no Matter node table in NVS (err %s, len %u)",
             esp_err_to_name(nerr), static_cast<unsigned>(nodes_len));
    return;
  }
  const bool have_ents =
      eerr == ESP_OK && ents_len == sizeof(g_nvs_ents_buf) &&
      g_nvs_ents_buf.magic == kEntitiesMagic;
  core::matter::SavedAddrs addrs;
  const bool have_addrs =
      aerr == ESP_OK && core::matter::decode_saved_addrs(addr_buf, addr_len, addrs);
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (nodes.node_id[i] == 0) continue;
    Slot& slot = g_slots[i];
    slot.used = true;
    slot.node_id = nodes.node_id[i];
    if (have_addrs) slot.addr = addrs.slots[i];
    if (!have_ents || g_nvs_ents_buf.count[i] == 0 ||
        g_nvs_ents_buf.count[i] > kEntitiesPerNode) {
      continue;
    }
    slot.entity_count = g_nvs_ents_buf.count[i];
    for (std::uint8_t e = 0; e < slot.entity_count; ++e) {
      const SavedEntity& src = g_nvs_ents_buf.ents[i][e];
      Entity& dst = slot.entities[e];
      dst.id = src.id;
      dst.device_type = static_cast<hubproto::DeviceType>(src.device_type);
      dst.attr_count = (src.attr_count <= kAttrsPerEntity) ? src.attr_count : 0;
      for (std::uint8_t a = 0; a < dst.attr_count; ++a) {
        dst.attrs[a].id = src.attrs[a].attr;
        dst.attrs[a].type = static_cast<hubproto::ValueType>(src.attrs[a].type);
        dst.attrs[a].endpoint = src.attrs[a].endpoint;
        dst.attrs[a].cluster = src.attrs[a].cluster;
        dst.attrs[a].path = src.attrs[a].path;
      }
    }
    if (slot.addr.used) {
      // IPv6 as four groups: this is only a boot-log line (human-readable), not
      // a persisted format — the bytes themselves ride byte-for-byte through
      // core::matter::SavedAddr.
      ESP_LOGI(kTag,
               "loaded Matter node 0x%016llx: %u entity(ies), addr [%02x%02x:%02x%02x:…:%02x%02x]:%u",
               static_cast<unsigned long long>(slot.node_id),
               static_cast<unsigned>(slot.entity_count),
               slot.addr.ipv6[0], slot.addr.ipv6[1], slot.addr.ipv6[2], slot.addr.ipv6[3],
               slot.addr.ipv6[14], slot.addr.ipv6[15], slot.addr.port);
    } else {
      ESP_LOGI(kTag,
               "loaded Matter node 0x%016llx: %u entity(ies), no address yet",
               static_cast<unsigned long long>(slot.node_id),
               static_cast<unsigned>(slot.entity_count));
    }
  }
}

// Persist the current g_slots back to NVS using the exact same layout as
// commissioner.cpp (`save_slots` / `save_entities` / `save_addrs`). Caller
// holds g_mu.
void save_to_nvs_locked() {
  SavedNodes nodes{};
  nodes.magic = kNodesMagic;
  std::memset(&g_nvs_ents_buf, 0, sizeof(g_nvs_ents_buf));
  g_nvs_ents_buf.magic = kEntitiesMagic;
  core::matter::SavedAddrs addrs{};

  for (std::size_t i = 0; i < kSlots; ++i) {
    const Slot& slot = g_slots[i];
    if (!slot.used || slot.node_id == 0) continue;
    nodes.node_id[i] = slot.node_id;
    addrs.slots[i] = slot.addr;
    g_nvs_ents_buf.count[i] = slot.entity_count;
    for (std::uint8_t e = 0; e < slot.entity_count; ++e) {
      const Entity& src = slot.entities[e];
      SavedEntity& dst = g_nvs_ents_buf.ents[i][e];
      dst.id = src.id;
      dst.device_type = static_cast<std::uint8_t>(src.device_type);
      dst.attr_count = src.attr_count;
      for (std::uint8_t a = 0; a < src.attr_count; ++a) {
        dst.attrs[a].attr = src.attrs[a].id;
        dst.attrs[a].type = static_cast<std::uint8_t>(src.attrs[a].type);
        dst.attrs[a].endpoint = src.attrs[a].endpoint;
        dst.attrs[a].cluster = src.attrs[a].cluster;
        dst.attrs[a].path = src.attrs[a].path;
      }
    }
  }

  std::uint8_t addr_buf[core::matter::kSavedAddrsSize]{};
  const bool addr_ok = core::matter::encode_saved_addrs(addrs, addr_buf, sizeof(addr_buf));

  nvs_handle_t handle;
  if (nvs_open(kNvsNamespace, NVS_READWRITE, &handle) != ESP_OK) {
    ESP_LOGW(kTag, "cannot open NVS to save Matter node table");
    return;
  }
  const esp_err_t nerr = nvs_set_blob(handle, kNodesKey, &nodes, sizeof(nodes));
  const esp_err_t eerr =
      nvs_set_blob(handle, kEntitiesKey, &g_nvs_ents_buf, sizeof(g_nvs_ents_buf));
  const esp_err_t aerr =
      addr_ok ? nvs_set_blob(handle, kAddrsKey, addr_buf, sizeof(addr_buf)) : ESP_FAIL;
  if (nerr == ESP_OK && eerr == ESP_OK) {
    nvs_commit(handle);
  } else {
    ESP_LOGW(kTag, "cannot save Matter node table (nodes=%s ents=%s addrs=%s)",
             esp_err_to_name(nerr), esp_err_to_name(eerr), esp_err_to_name(aerr));
  }
  nvs_close(handle);
}

// Hand the loaded nodes to the subscription module: it opens a CASE session
// to each one (by the saved address) and turns the incoming reports into
// STATE. Without it the devices are in the app but their readings are stuck at
// whatever they were when the commissioner image gave the chip back.
//
// The table is copied out of the slots, because the subscription module keeps
// its own copy (it outlives this call).
std::size_t start_subscriptions() {
  static matter_subscription::Node nodes[kSlots];
  for (auto& n : nodes) n = matter_subscription::Node{};
  std::size_t count = 0;
  for (const Slot& slot : g_slots) {
    if (!slot.used || slot.node_id == 0) continue;
    matter_subscription::Node& node = nodes[count];
    node.node_id = slot.node_id;
    node.addr_used = slot.addr.used;
    node.addr_port = slot.addr.port;
    std::memcpy(node.addr_ipv6, slot.addr.ipv6, core::matter::kIpv6Len);
    node.entity_count = slot.entity_count;
    for (std::uint8_t e = 0; e < slot.entity_count; ++e) {
      const Entity& src = slot.entities[e];
      matter_subscription::Entity& dst = node.entities[e];
      dst.id = src.id;
      dst.attr_count = src.attr_count;
      for (std::uint8_t a = 0; a < src.attr_count; ++a) {
        dst.attrs[a].attr = src.attrs[a].id;
        dst.attrs[a].endpoint = src.attrs[a].endpoint;
        dst.attrs[a].cluster = src.attrs[a].cluster;
        dst.attrs[a].path = src.attrs[a].path;
      }
    }
    ++count;
  }
  if (count == 0) return 0;
  return matter_subscription::start(g_bus, nodes, count);
}

void publish_declare(const Entity& e) {
  hubproto::AttrDecl attrs[kAttrsPerEntity] = {};
  for (std::uint8_t i = 0; i < e.attr_count; ++i) {
    attrs[i].attr_id = e.attrs[i].id;
    attrs[i].value_type = e.attrs[i].type;
    // The flags of a Matter-sourced attribute come from the Binding table
    // (readable, writable, reportable). A missing binding keeps the default
    // of "readable + reportable", which is right for every sensor attribute
    // this image serves.
    const core::matter::Binding* b = core::matter::binding_for_attr(e.attrs[i].id);
    attrs[i].flags =
        (b != nullptr) ? b->flags : (hubproto::kFlagReadable | hubproto::kFlagReportable);
  }
  std::uint8_t buf[hubproto::declare_size(kAttrsPerEntity)] = {};
  const auto enc = hubproto::encode_declare(e.id, e.device_type, attrs, e.attr_count,
                                            nullptr, buf, sizeof(buf));
  if (!enc.ok) {
    ESP_LOGE(kTag,
             "the DECLARE of entity 0x%04x does not fit into %u bytes",
             static_cast<unsigned>(e.id), static_cast<unsigned>(sizeof(buf)));
    return;
  }
  g_bus->publish(header(hubproto::MsgType::Declare, e.id), buf, enc.len);
}

// HELLO is the "a new chip appeared" primitive — the brain answers it with a
// QUERY. Publishing it from on_query() would turn every answered QUERY into a
// fresh one, and the pseudo-chip would loop between HELLO and DECLARE until
// the brain gave up. publish_hello() sends it at most once, matching
// commissioner.cpp's `g_announced` guard.
bool g_announced = false;

void publish_hello() {
  if (g_announced) return;
  g_announced = true;
  g_bus->publish(header(hubproto::MsgType::Hello), nullptr, 0);
  ESP_LOGI(kTag, "the Matter pseudo-chip (chip 0x%02x) announced itself",
           commissioner::kChipId);
}

void publish_cycle() {
  if (g_bus == nullptr) return;
  publish_hello();
  // Copy one Entity (~136 B) at a time under g_mu so we neither hold the mutex
  // during bus publish nor overflow the `main` task stack with an array of 16.
  std::size_t count = 0;
  for (std::size_t s = 0; s < kSlots; ++s) {
    for (std::uint8_t e = 0; e < kEntitiesPerNode; ++e) {
      Entity copy{};
      bool present = false;
      if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
      if (g_slots[s].used && e < g_slots[s].entity_count) {
        copy = g_slots[s].entities[e];
        present = true;
      }
      if (g_mu != nullptr) xSemaphoreGive(g_mu);
      if (!present) break;
      publish_declare(copy);
      ++count;
    }
  }
  g_bus->publish(header(hubproto::MsgType::DeclareEnd), nullptr, 0);
  g_bus->publish(header(hubproto::MsgType::Heartbeat), nullptr, 0);
  ESP_LOGI(kTag, "chip 0x%02x announced %u entity(ies)", commissioner::kChipId,
           static_cast<unsigned>(count));
}

void heartbeat_task(void* /*arg*/) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(kHeartbeatMs));
    // The last device was unpaired: the pseudo-chip has nothing to announce,
    // so it stops speaking (see g_quiet). The brain then forgets chip 0x03
    // instead of counting it as a chip that keeps going quiet.
    if (g_quiet.load()) continue;
    if (g_bus != nullptr) {
      g_bus->publish(header(hubproto::MsgType::Heartbeat), nullptr, 0);
    }
  }
}

}  // namespace

void start(core::Bus* bus) {
  if (g_started.exchange(true)) return;
  g_bus = bus;
  g_mu = xSemaphoreCreateMutex();
  load_from_nvs();
  // Nothing persisted: the commissioner has not added anything yet. No
  // pseudo-chip then — the app has nothing to show, and the brain's monitor
  // leaves chip 0x03 absent rather than silent.
  bool any = false;
  for (const Slot& s : g_slots) {
    if (s.used) { any = true; break; }
  }
  if (!any) {
    ESP_LOGI(kTag, "no Matter devices persisted — chip 0x%02x stays absent",
             commissioner::kChipId);
    return;
  }
  g_quiet.store(false);
  publish_cycle();
  if (xTaskCreate(heartbeat_task, "matter_sub", 2048, nullptr, 3, nullptr) != pdPASS) {
    ESP_LOGW(kTag, "could not create the heartbeat task — chip 0x%02x may go silent",
             commissioner::kChipId);
  }
  // The live values: subscribe to the saved nodes, so the readings do not stop
  // where the commissioning left them. This is what turns "the device is in
  // the app but shows 0" into "the device is in the app and shows the
  // temperature".
  //
  // It runs after publish_cycle() on purpose: the DECLAREs tell the brain
  // which entity carries which attribute, and the STATE frames that follow
  // would be dropped by the brain's registry if the entity were not declared
  // yet (the value type comes from the DECLARE).
  const std::size_t subscribed = start_subscriptions();
  if (subscribed > 0) {
    ESP_LOGI(kTag, "subscribed to %u Matter node(s) — the values are live",
             static_cast<unsigned>(subscribed));
  }
}

void on_query() {
  if (!g_started.load()) return;
  // The brain asks chip 0x03 to declare itself again — but only while it has
  // something to declare. After the last device was unpaired the pseudo-chip
  // is silent, exactly as it was before it ever existed.
  if (g_quiet.load()) return;
  publish_cycle();
}

bool unpair(std::uint16_t entity_id) {
  if (!g_started.load() || g_bus == nullptr) return false;
  std::uint64_t node_id = 0;
  std::uint16_t ids[kEntitiesPerNode] = {};
  std::uint8_t count = 0;

  if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
  int slot_idx = -1;
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (!g_slots[i].used) continue;
    for (std::uint8_t e = 0; e < g_slots[i].entity_count; ++e) {
      if (g_slots[i].entities[e].id == entity_id) {
        slot_idx = static_cast<int>(i);
        break;
      }
    }
    if (slot_idx >= 0) break;
  }
  if (slot_idx >= 0) {
    Slot& slot = g_slots[slot_idx];
    node_id = slot.node_id;
    count = slot.entity_count;
    for (std::uint8_t e = 0; e < count; ++e) ids[e] = slot.entities[e].id;
    slot = Slot{};
    save_to_nvs_locked();
  }
  if (g_mu != nullptr) xSemaphoreGive(g_mu);

  if (slot_idx < 0) {
    ESP_LOGW(kTag, "unpair: entity 0x%04x is not a Matter device",
             static_cast<unsigned>(entity_id));
    return false;
  }

  matter_subscription::remove_node(node_id);
  for (std::uint8_t e = 0; e < count; ++e) {
    g_bus->publish(header(hubproto::MsgType::Undeclare, ids[e]), nullptr, 0);
  }
  ESP_LOGI(kTag, "unpair: removed Matter node 0x%016llx (%u entity(ies))",
           static_cast<unsigned long long>(node_id), static_cast<unsigned>(count));

  // The last device is gone: the pseudo-chip has nothing left to announce, so
  // it goes quiet (no heartbeat, no answer to the brain's QUERY) — the same
  // state it is in at boot when the commissioner never ran. Without this the
  // brain keeps counting a chip that announces nothing and flaps it
  // lost/resumed every minute.
  if (!table_has_devices()) {
    g_quiet.store(true);
    ESP_LOGI(kTag, "the last Matter device is gone — chip 0x%02x goes quiet",
             commissioner::kChipId);
  }
  return true;
}

bool identify(std::uint16_t entity_id, std::uint16_t seconds) {
  if (!g_started.load()) return false;
  std::uint64_t node_id = 0;
  std::uint16_t endpoint = 1;
  bool found = false;

  if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
  for (std::size_t i = 0; i < kSlots && !found; ++i) {
    if (!g_slots[i].used) continue;
    for (std::uint8_t e = 0; e < g_slots[i].entity_count; ++e) {
      if (g_slots[i].entities[e].id == entity_id) {
        node_id = g_slots[i].node_id;
        if (g_slots[i].entities[e].attr_count > 0 &&
            g_slots[i].entities[e].attrs[0].endpoint != 0) {
          endpoint = g_slots[i].entities[e].attrs[0].endpoint;
        }
        found = true;
        break;
      }
    }
  }
  if (g_mu != nullptr) xSemaphoreGive(g_mu);

  if (!found) {
    ESP_LOGW(kTag, "identify: entity 0x%04x is not a Matter device",
             static_cast<unsigned>(entity_id));
    return false;
  }
  ESP_LOGI(kTag, "identify: entity 0x%04x -> node 0x%016llx ep %u for %u s",
           static_cast<unsigned>(entity_id), static_cast<unsigned long long>(node_id),
           static_cast<unsigned>(endpoint), static_cast<unsigned>(seconds));
  return matter_subscription::identify(node_id, endpoint, seconds);
}

}  // namespace matter_subscriber
