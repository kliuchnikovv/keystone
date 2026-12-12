// See matter_subscriber.hpp. This file is only compiled into the server image:
// the commissioner image already does the same job through commissioner.cpp
// while it is running.

#include "matter_subscriber.hpp"

#include "commissioner.hpp"  // kChipId, kBootId — the same identity in both images
#include "core/bus.hpp"
#include "core/matter_entity.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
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

constexpr std::size_t kSlots = 4;
constexpr std::size_t kEntitiesPerNode = core::matter::kNodeEntities;
constexpr std::size_t kAttrsPerEntity = core::matter::kNodeEntityAttrs;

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

struct Entity {
  std::uint16_t id = 0;
  hubproto::DeviceType device_type = hubproto::DeviceType::Sensor;
  std::uint8_t attr_count = 0;
  hubproto::ValueType attr_types[kAttrsPerEntity] = {};
  std::uint8_t attr_ids[kAttrsPerEntity] = {};
};

struct Slot {
  bool used = false;
  std::uint64_t node_id = 0;
  std::uint8_t entity_count = 0;
  Entity entities[kEntitiesPerNode] = {};
};

Slot g_slots[kSlots];

core::Bus* g_bus = nullptr;
// Heartbeat interval: the same 5 s every chip uses (chip_monitor's
// silent_after_ms is 20 s, 4 missed heartbeats). A shorter interval would
// waste UART; a longer one risks the brain declaring us silent too soon.
constexpr TickType_t kHeartbeatMs = 5000;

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
  SavedEntities ents{};
  std::size_t ents_len = sizeof(ents);
  const esp_err_t eerr = nvs_get_blob(handle, kEntitiesKey, &ents, &ents_len);
  nvs_close(handle);
  if (nerr != ESP_OK || nodes_len != sizeof(nodes) || nodes.magic != kNodesMagic) {
    ESP_LOGI(kTag, "no Matter node table in NVS (err %s, len %u)",
             esp_err_to_name(nerr), static_cast<unsigned>(nodes_len));
    return;
  }
  const bool have_ents =
      eerr == ESP_OK && ents_len == sizeof(ents) && ents.magic == kEntitiesMagic;
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (nodes.node_id[i] == 0) continue;
    Slot& slot = g_slots[i];
    slot.used = true;
    slot.node_id = nodes.node_id[i];
    if (!have_ents || ents.count[i] == 0 || ents.count[i] > kEntitiesPerNode) continue;
    slot.entity_count = ents.count[i];
    for (std::uint8_t e = 0; e < slot.entity_count; ++e) {
      const SavedEntity& src = ents.ents[i][e];
      Entity& dst = slot.entities[e];
      dst.id = src.id;
      dst.device_type = static_cast<hubproto::DeviceType>(src.device_type);
      dst.attr_count = (src.attr_count <= kAttrsPerEntity) ? src.attr_count : 0;
      for (std::uint8_t a = 0; a < dst.attr_count; ++a) {
        dst.attr_ids[a] = src.attrs[a].attr;
        dst.attr_types[a] = static_cast<hubproto::ValueType>(src.attrs[a].type);
      }
    }
    ESP_LOGI(kTag,
             "loaded Matter node 0x%016llx: %u entity(ies)",
             static_cast<unsigned long long>(slot.node_id),
             static_cast<unsigned>(slot.entity_count));
  }
}

void publish_declare(const Entity& e) {
  hubproto::AttrDecl attrs[kAttrsPerEntity] = {};
  for (std::uint8_t i = 0; i < e.attr_count; ++i) {
    attrs[i].attr_id = e.attr_ids[i];
    attrs[i].value_type = e.attr_types[i];
    // The flags of a Matter-sourced attribute come from the Binding table
    // (readable, writable, reportable). A missing binding keeps the default
    // of "readable + reportable", which is right for every sensor attribute
    // this image serves.
    const core::matter::Binding* b = core::matter::binding_for_attr(e.attr_ids[i]);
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
  std::size_t count = 0;
  for (const Slot& s : g_slots) {
    if (!s.used) continue;
    for (std::uint8_t e = 0; e < s.entity_count; ++e) {
      publish_declare(s.entities[e]);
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
    if (g_bus != nullptr) {
      g_bus->publish(header(hubproto::MsgType::Heartbeat), nullptr, 0);
    }
  }
}

}  // namespace

void start(core::Bus* bus) {
  if (g_started.exchange(true)) return;
  g_bus = bus;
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
  publish_cycle();
  if (xTaskCreate(heartbeat_task, "matter_sub", 2048, nullptr, 3, nullptr) != pdPASS) {
    ESP_LOGW(kTag, "could not create the heartbeat task — chip 0x%02x may go silent",
             commissioner::kChipId);
  }
}

void on_query() {
  if (!g_started.load()) return;
  publish_cycle();
}

}  // namespace matter_subscriber
