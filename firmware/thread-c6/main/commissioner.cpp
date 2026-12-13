// The brain's own Matter commissioner. See matter_bridge.hpp for why this exists and for
// the shape of the interface; this file is the half that knows CHIP.
//
// One task owns every CHIP call (commission, read Descriptor, subscribe, invoke/write) and
// every publish into the hub bus. CHIP's own callbacks only enqueue small requests, so the
// entity table is touched by exactly one task. The one exception is the descriptor read,
// whose reports land in a static buffer (only one read is in flight at a time) and whose
// completion is handed to the worker as a request.

#include "commissioner.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <optional>
#include <utility>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <nvs.h>

#include <esp_matter.h>
#include <esp_matter_client.h>
#include <esp_matter_controller_client.h>
#include <esp_matter_controller_cluster_command.h>
#include <esp_matter_controller_commissioning_window_opener.h>
#include <esp_matter_controller_pairing_command.h>
#include <esp_matter_controller_read_command.h>
#include <esp_matter_controller_subscribe_command.h>
#include <esp_matter_controller_utils.h>
#include <esp_matter_controller_write_command.h>
#include <esp_random.h>

#include <app-common/zap-generated/cluster-objects.h>
#include <app/data-model/Decode.h>
#include <lib/core/TLVReader.h>

#include "core/app_protocol.hpp"
#include "core/app_requests.hpp"
#include "core/matter_addr.hpp"
#include "core/matter_entity.hpp"
#include "core/matter_onboarding.hpp"
#include "hubproto/version.hpp"

// The operational-address table the server image reads from NVS (see
// matter_subscriber.cpp). PeerAddress + IPAddress have the helpers that turn a
// resolved CASE session into the 16 raw IPv6 bytes we save.
#include <app/CASESessionManager.h>
#include <inet/IPAddress.h>
#include <transport/raw/PeerAddress.h>

namespace commissioner {
namespace {

constexpr const char* kTag = "matter_bridge";

// The pseudo-chip's boot id. It never changes inside one brain boot, so the core never
// invalidates the declarations behind our back. It is shared with the MatterResult
// reports (commissioner_mode.cpp) — they have to carry the same value, or the core
// would see a "new boot" and wipe the entities it just declared.
constexpr std::uint8_t kBootId = commissioner::kBootId;

// Four nodes, four entities each (matter_entity.hpp's kNodeEntities); entity ids live in
// the 0x0300 range, mirroring the Zigbee chip's 0x0100 one. kSlots must match the server
// image's matter_subscriber kSlots and core::matter::kAddrSlots — the NVS blob is shared.
constexpr std::size_t kSlots = 4;
static_assert(kSlots == core::matter::kAddrSlots, "kSlots drift: Step 2 NVS blob would not match");
constexpr std::size_t kEntitiesPerNode = core::matter::kNodeEntities;
constexpr std::size_t kAttrsPerEntity = core::matter::kNodeEntityAttrs;

// A node id we mint for a device added from the app. Console commissioning supplies its
// own; both end up in the same table.
constexpr std::uint64_t kNodeIdBase = 0x00414B5300000000ULL;  // "AKS" in the high bytes

// The Descriptor cluster and the attributes that tell us what an endpoint is.
constexpr std::uint16_t kDescriptorEndpointWildcard = 0xFFFF;
constexpr std::uint32_t kDescriptorCluster = 0x001D;
constexpr std::uint32_t kDeviceTypeListAttribute = 0x0000;
constexpr std::uint32_t kServerListAttribute = 0x0001;
// The feature map of a cluster (0xFFFD): the bits that say what the cluster supports. The
// Power Source cluster uses it to say whether it describes a battery (BAT) or a mains supply
// (WIRED) — the cluster itself is the same either way.
constexpr std::uint32_t kFeatureMapAttribute = 0xFFFD;
// ClientList (0x0002) is deliberately not read. The one cluster the hub looks
// for here — Identify, the blink — is a *server* cluster on the device that
// blinks, so the ServerList is where it lives.

// What a descriptor read collects: a handful of endpoints per node, and only the device
// types and cluster ids this bridge can use. Bigger than any device a home has, small
// enough to stay in internal DRAM.
constexpr std::size_t kMaxEndpoints = 12;
constexpr std::size_t kMaxDeviceTypes = 4;
constexpr std::size_t kMaxClusters = 16;

// How long the worker waits for the co-processor's Thread dataset (the console's own
// command used 15 s) and for a descriptor read to finish (CHIP's own interaction timeout
// is longer, but a device that says nothing must not pin the worker forever).
constexpr std::uint32_t kDatasetWaitMs = 15000;

// A heartbeat every five seconds keeps ChipMonitor from declaring the pseudo-chip lost
// (silent_after_ms is 20 s). State reports from a sleepy sensor are far rarer than that.
constexpr std::uint32_t kHeartbeatMs = 5000;

// One attribute of one entity and where it lives on the Matter node.
struct RuntimeAttr {
  std::uint8_t attr = 0;
  hubproto::ValueType type = hubproto::ValueType::Bool;
  std::uint16_t endpoint = 0;
  std::uint32_t cluster = 0;
  std::uint32_t path = 0;
};

struct RuntimeEntity {
  std::uint16_t id = 0;
  hubproto::DeviceType device_type = hubproto::DeviceType::Sensor;
  std::uint8_t attr_count = 0;
  RuntimeAttr attrs[kAttrsPerEntity] = {};
};

struct RuntimeNode {
  bool used = false;
  // The descriptor of this node was read and its entities (if any) were
  // published. A node with no entities can still be "modelled" — the hub's
  // own Matter bridge is exactly that: it has no entities of its own.
  bool modelled = false;
  std::uint64_t node_id = 0;
  std::uint8_t entity_count = 0;
  RuntimeEntity entities[kEntitiesPerNode] = {};
  // The endpoint that has the Identify cluster (the blink). It is a *server*
  // cluster — the device blinks, not the hub — so the Descriptor's ServerList
  // says where it lives. 0 = the root endpoint, which is where most devices put it.
  std::uint16_t identify_endpoint = 0;
  // Whether this device has the Identify cluster at all (a sensor without it
  // cannot be told to blink).
  bool has_identify = false;
  // The last entity list that worked, kept separately from the one above.
  //
  // `entities` is what the *current* descriptor read produced; it is empty when
  // the read failed (the device is asleep, out of range, mid-reboot). The hub's
  // registry, however, was just cleared for this chip — so a republish that
  // declared nothing would leave the sensor missing from the app, and it would
  // only come back when the device happened to answer.
  //
  // Keeping the last known list means the bridge can always re-declare the
  // device it knew about: the hub keeps showing it, and the values resume as
  // soon as the device reports them again. A device that really left is removed
  // explicitly (the app's "Remove device"), not by a failed read.
  std::uint8_t known_entity_count = 0;
  RuntimeEntity known_entities[kEntitiesPerNode] = {};
  bool has_known_entities = false;
  // Step 2: the operational address the server image needs so it can keep the
  // subscription alive without going through DNS-SD. True once the address has
  // been written to NVS for this boot — a subsequent attribute report does not
  // re-write the same bytes (NVS wear). A new CASE on a new address trips it
  // again through kAddrChanged, which is sent whenever UpdatePeerAddress runs.
  bool addr_saved = false;
};

RuntimeNode g_nodes[kSlots];

// ---- the queue between CHIP callbacks and the worker -------------------------------------
enum class Op : std::uint8_t {
  kCommissionQr = 1,     // the app's QR bytes
  kCommissionPin,        // console: node id + passcode + discriminator
  kCommissionCode,       // console: a manual code / MT: string
  kCancel,               // abort the attempt in flight
  kCommand,              // a COMMAND from the hub core
  kAttribute,            // a value reported by a subscription
  kDescriptorDone,       // the descriptor read finished; the data is in g_build
  kDescriptorFailed,     // it did not
  kPowerSourceDone,      // the Power Source feature maps were read; the data is in g_build
  kCommissioned,         // CHIP finished the commissioning of a node
  kCommissionFailed,     // ... and it failed
  kPaseFailed,           // PASE never came up (the BLE scan found nothing, or the
                         // handshake was refused)
  kRestoreNext,          // read the descriptor of the next saved node
  kRepublish,            // re-send every DECLARE (the core asked with QUERY)
  kShareOpen,            // open a commissioning window on a commissioned node (multi-admin)
  kShareResult,          // SDK's commissioning_window_opener callback — manual code or failure
  kIdentify,             // make a device identify itself (the Identify command)
  kUnpair,               // take a device out of the fabric (the app's Remove device)
};

struct Request {
  Op op = Op::kCancel;
  std::uint16_t seq = 0;
  std::uint64_t node_id = 0;
  std::uint32_t pincode = 0;
  std::uint16_t discriminator = 0;
  std::uint8_t kind = 0;   // payload kind, or the type of an attribute report
  std::uint8_t len = 0;
  std::uint8_t bytes[hubproto::kMatterMaxPayload] = {};
  // An attribute report, in the shape the TLV layer handed it over.
  std::uint16_t endpoint = 0;
  std::uint32_t cluster = 0;
  std::uint32_t path = 0;
  std::int64_t signed_value = 0;
  std::uint64_t unsigned_value = 0;
  bool boolean = false;
  // The CHIP error of a failed attempt, as a small code (see attr_code).
  std::uint8_t code = 0;
  // The identify request: which entity, and for how long.
  std::uint16_t entity = 0;
  std::uint16_t seconds = 0;
};

QueueHandle_t g_queue = nullptr;
TaskHandle_t g_task = nullptr;
bool g_started = false;

void* g_ctx = nullptr;
Sink g_sink = nullptr;
DatasetFn g_dataset = nullptr;
ProgressFn g_progress = nullptr;
Mirror g_mirror = nullptr;
void* g_mirror_ctx = nullptr;
// The co-processor that carries the hub's Matter bridge: the mirror of the
// Matter frames goes there (and only there).
constexpr std::uint8_t kMirrorChipId = 0x02;

std::atomic<bool> g_controller_ready{false};
std::atomic<bool> g_attempt_active{false};

// Multi-admin: open a commissioning window on a node this hub already owns so
// another admin (Apple Home, Google Home) can join the same device. Only one at
// a time — the SDK's opener is a singleton without a user-data channel, so the
// callback has nothing but global state to hand back.
std::atomic<bool> g_share_active{false};
std::uint16_t g_share_entity = 0;
void* g_share_ctx = nullptr;
ShareFn g_share_fn = nullptr;

// Worker-only: the slot/node reserved for the attempt in flight and whether it has been
// saved (a saved slot survives a failed descriptor read so the next boot retries it).
int g_attempt_slot = -1;
bool g_attempt_saved = false;
std::uint64_t g_pair_node = 0;

// The NVS table is read on the worker too, not in restore(): the worker may already be
// republishing (a QUERY from the core answers the first heartbeat), and g_nodes belongs to it.
bool g_slots_loaded = false;

// ---- descriptor collection (CHIP task writes, worker reads after kDescriptorDone) --------
struct DescriptorEndpoint {
  std::uint16_t endpoint = 0;
  std::uint8_t device_type_count = 0;
  std::uint8_t cluster_count = 0;
  std::uint16_t device_types[kMaxDeviceTypes] = {};
  std::uint32_t clusters[kMaxClusters] = {};
  // Whether this endpoint has the Identify cluster (the blink). Identify is a
  // *server* cluster on the device that blinks, so it is looked for in the
  // ServerList — and flagged as the list is decoded rather than searched for
  // afterwards, so a server list longer than `clusters` cannot hide it.
  bool has_identify = false;
  // The feature map of the Power Source cluster on this endpoint (0xFFFD of that cluster).
  // The cluster describes *a* power source: a mains-powered device carries it with the WIRED
  // feature and no battery, so only the BAT bit makes it a battery. 0 = not read (or no such
  // cluster on the endpoint).
  std::uint32_t power_source_features = 0;
};

struct DescriptorBuild {
  bool active = false;
  std::uint64_t node_id = 0;
  std::uint8_t slot = 0;
  std::uint8_t endpoint_count = 0;
  DescriptorEndpoint endpoints[kMaxEndpoints] = {};
};
DescriptorBuild g_build;

// ---- publishing into the hub bus ---------------------------------------------------------
void report(hubproto::MatterState state, hubproto::MatterCode code, std::uint16_t entity) {
  ESP_LOGI(kTag, "matter: %s (%s), entity 0x%04x", core::app::matter_state_name(state),
           core::app::matter_code_name(code), static_cast<unsigned>(entity));
  if (g_progress != nullptr) g_progress(g_ctx, state, code, entity);
}

void publish(const hubproto::Header& h, const std::uint8_t* payload, std::size_t len) {
  if (g_sink != nullptr) g_sink(g_ctx, h, payload, len);
}

// The same frame on its way to the co-processor that carries the hub's Matter
// bridge: the Matter devices the hub controls must show up inside the hub,
// next to the Zigbee ones. The copy goes straight into the UART — through the
// core it would take the entity away from the Matter pseudo-chip (the
// registry overwrites the owner on every DECLARE).
void publish_mirror(const hubproto::Header& h, const std::uint8_t* payload, std::size_t len) {
  if (g_mirror == nullptr) return;
  hubproto::Header m = h;
  m.chip_id = kMirrorChipId;
  g_mirror(g_mirror_ctx, m, payload, len);
}

hubproto::Header header(hubproto::MsgType type, std::uint16_t entity, std::uint16_t seq = 0) {
  hubproto::Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = type;
  h.chip_id = kChipId;
  h.boot_id = kBootId;
  h.seq = seq;
  h.entity_id = entity;
  return h;
}

// The pseudo-chip announces itself like every other chip.
//
// The core learns a chip from its first message and asks it to declare (a
// QUERY); the DECLARE that arrives in the same breath is dropped, because the
// core starts a fresh declaration cycle instead. That is fine for a real chip
// (it answers the QUERY), but it made the Matter entities appear only after a
// round trip — and a reader who looked at the registry right after the
// "node ... -> N entities" line saw a device that was not there yet. The HELLO
// makes the order explicit: announce, then declare.
bool g_announced = false;

void publish_hello() {
  if (g_announced) return;
  g_announced = true;
  publish(header(hubproto::MsgType::Hello, 0), nullptr, 0);
  ESP_LOGI(kTag, "the Matter pseudo-chip (chip 0x%02x) announced itself", kChipId);
}

void publish_declare(const RuntimeEntity& entity) {
  hubproto::AttrDecl attrs[kAttrsPerEntity] = {};
  for (std::uint8_t i = 0; i < entity.attr_count; ++i) {
    attrs[i] = hubproto::AttrDecl{entity.attrs[i].attr, entity.attrs[i].type, 0};
    attrs[i].flags = hubproto::kFlagReadable | hubproto::kFlagReportable;
    const core::matter::Binding* b = core::matter::binding_for_attr(entity.attrs[i].attr);
    if (b != nullptr) attrs[i].flags = b->flags;
  }
  // The buffer has to hold the whole DECLARE: the fixed part (entity id,
  // device type, attribute count) plus three bytes per attribute. A buffer
  // one byte short makes the encoder fail — and the DECLARE would be lost
  // without a word.
  std::uint8_t buf[hubproto::declare_size(kAttrsPerEntity)] = {};
  // No name: the hub's registry holds the names, and it mirrors its own
  // DECLAREs to the co-processor with them.
  const auto enc = hubproto::encode_declare(entity.id, entity.device_type, attrs,
                                            entity.attr_count, nullptr, buf, sizeof(buf));
  if (!enc.ok) {
    ESP_LOGE(kTag, "the DECLARE of entity 0x%04x does not fit into %u bytes",
             static_cast<unsigned>(entity.id), static_cast<unsigned>(sizeof(buf)));
    return;
  }
  publish_hello();
  const hubproto::Header h = header(hubproto::MsgType::Declare, entity.id);
  publish(h, buf, enc.len);
  publish_mirror(h, buf, enc.len);
  ESP_LOGI(kTag, "declared entity 0x%04x (%u attributes) to the hub and to the co-processor",
           static_cast<unsigned>(entity.id), static_cast<unsigned>(entity.attr_count));
}

void publish_declare_end() {
  publish(header(hubproto::MsgType::DeclareEnd, 0), nullptr, 0);
}

void publish_state(std::uint16_t entity, std::uint8_t attr, const hubproto::Value& value) {
  const hubproto::StateEntry entry{attr, value};
  std::uint8_t buf[2 + 1 + 1 + 4] = {};
  const auto enc = hubproto::encode_state(entity, &entry, 1, buf, sizeof(buf));
  if (!enc.ok) return;
  const hubproto::Header h = header(hubproto::MsgType::State, entity);
  publish(h, buf, enc.len);
  publish_mirror(h, buf, enc.len);
}

void publish_ack(std::uint16_t seq, std::uint16_t entity, hubproto::CmdAckStatus status) {
  std::uint8_t buf[1] = {};
  const auto enc = hubproto::encode_cmd_ack(status, buf, sizeof(buf));
  if (!enc.ok) return;
  publish(header(hubproto::MsgType::CmdAck, entity, seq), buf, enc.len);
}

void publish_heartbeat() {
  publish(header(hubproto::MsgType::Heartbeat, 0), nullptr, 0);
}

// ---- NVS ---------------------------------------------------------------------------------
constexpr const char* kNodeNamespace = "matter";
constexpr const char* kNodesKey = "nodes";
constexpr std::uint32_t kNodesMagic = 0x4D54524EU;  // "MTRN"

// The entity list of every node, as it was last read. It is kept so that a
// bridge that cannot reach a device right now still declares it: the hub's
// registry is cleared on every declaration cycle, and a node that answers
// later would otherwise be missing from the app until the next read.
//
// Without this, a device that is asleep (or out of range) at the moment the hub
// restarts disappears from the app and stays gone — that is the "the sensor
// vanished" case.
constexpr const char* kEntitiesKey = "ents";
constexpr std::uint32_t kEntitiesMagic = 0x4D54454EU;  // "MTEN"
// The operational addresses of the saved nodes (Step 2). The schema lives in
// core/matter_addr.hpp so the server image reads the same bytes; "addrs" is
// the key both images use.
constexpr const char* kAddrsKey = "addrs";

// The worker-only cache of what we last wrote to kAddrsKey. The commissioner
// mutates it after every fresh CASE session and writes it back to NVS in one
// go — a per-slot save would hit more sectors for the same work.
core::matter::SavedAddrs g_addrs;

struct SavedNodes {
  std::uint32_t magic;
  std::uint64_t node_id[kSlots];
};

// The persisted form of one entity. It mirrors RuntimeEntity/RuntimeAttr, but
// packed by hand: the structures have padding, and a blob in NVS must be
// exactly the same bytes on every boot.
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

struct SavedEntities {
  std::uint32_t magic;
  std::uint8_t count[kSlots];               // entities per node
  SavedEntity ents[kSlots][kEntitiesPerNode];
};

void save_slots() {
  SavedNodes saved{};
  saved.magic = kNodesMagic;
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (g_nodes[i].used) saved.node_id[i] = g_nodes[i].node_id;
  }
  nvs_handle_t handle;
  if (nvs_open(kNodeNamespace, NVS_READWRITE, &handle) != ESP_OK) {
    ESP_LOGW(kTag, "cannot save the Matter node table");
    return;
  }
  const esp_err_t err = nvs_set_blob(handle, kNodesKey, &saved, sizeof(saved));
  if (err == ESP_OK) nvs_commit(handle);
  nvs_close(handle);
  if (err != ESP_OK) ESP_LOGW(kTag, "cannot save the Matter node table: %s", esp_err_to_name(err));
}

// The entity list of every node, saved next to the node ids.
void save_entities() {
  SavedEntities saved{};
  saved.magic = kEntitiesMagic;
  for (std::size_t i = 0; i < kSlots; ++i) {
    const RuntimeNode& node = g_nodes[i];
    if (!node.used || !node.has_known_entities) continue;
    saved.count[i] = node.known_entity_count;
    for (std::uint8_t e = 0; e < node.known_entity_count; ++e) {
      const RuntimeEntity& src = node.known_entities[e];
      SavedEntity& dst = saved.ents[i][e];
      dst.id = src.id;
      dst.device_type = static_cast<std::uint8_t>(src.device_type);
      dst.attr_count = src.attr_count;
      for (std::uint8_t a = 0; a < src.attr_count; ++a) {
        dst.attrs[a].attr = src.attrs[a].attr;
        dst.attrs[a].type = static_cast<std::uint8_t>(src.attrs[a].type);
        dst.attrs[a].endpoint = src.attrs[a].endpoint;
        dst.attrs[a].cluster = src.attrs[a].cluster;
        dst.attrs[a].path = src.attrs[a].path;
      }
    }
  }
  nvs_handle_t handle;
  if (nvs_open(kNodeNamespace, NVS_READWRITE, &handle) != ESP_OK) {
    ESP_LOGW(kTag, "cannot save the Matter entity table");
    return;
  }
  const esp_err_t err = nvs_set_blob(handle, kEntitiesKey, &saved, sizeof(saved));
  if (err == ESP_OK) nvs_commit(handle);
  nvs_close(handle);
  if (err != ESP_OK) ESP_LOGW(kTag, "cannot save the Matter entity table: %s", esp_err_to_name(err));
}

// The operational addresses of the saved nodes (Step 2). A missing blob is
// treated the same as "no saved address": the commissioner will fill them in
// as soon as the CASE sessions come up. See load_slots() for how this fits in.
void load_addrs() {
  std::uint8_t buf[core::matter::kSavedAddrsSize]{};
  std::size_t len = sizeof(buf);
  nvs_handle_t handle;
  if (nvs_open(kNodeNamespace, NVS_READONLY, &handle) != ESP_OK) return;
  const esp_err_t err = nvs_get_blob(handle, kAddrsKey, buf, &len);
  nvs_close(handle);
  if (err != ESP_OK) return;
  core::matter::SavedAddrs tmp;
  if (!core::matter::decode_saved_addrs(buf, len, tmp)) {
    ESP_LOGW(kTag, "the operational-address blob did not decode — starting empty");
    return;
  }
  g_addrs = tmp;
}

void save_addrs() {
  std::uint8_t buf[core::matter::kSavedAddrsSize]{};
  if (!core::matter::encode_saved_addrs(g_addrs, buf, sizeof(buf))) {
    ESP_LOGW(kTag, "cannot encode the operational-address blob");
    return;
  }
  nvs_handle_t handle;
  if (nvs_open(kNodeNamespace, NVS_READWRITE, &handle) != ESP_OK) {
    ESP_LOGW(kTag, "cannot save the operational-address blob");
    return;
  }
  const esp_err_t err = nvs_set_blob(handle, kAddrsKey, buf, sizeof(buf));
  if (err == ESP_OK) nvs_commit(handle);
  nvs_close(handle);
  if (err != ESP_OK) {
    ESP_LOGW(kTag, "cannot save the operational-address blob: %s", esp_err_to_name(err));
  }
}

// The entity lists the hub knew last time. A node that cannot be reached now
// still gets its entities back from here.
void load_entities() {
  SavedEntities saved{};
  std::size_t len = sizeof(saved);
  nvs_handle_t handle;
  if (nvs_open(kNodeNamespace, NVS_READONLY, &handle) != ESP_OK) return;
  const esp_err_t err = nvs_get_blob(handle, kEntitiesKey, &saved, &len);
  nvs_close(handle);
  if (err != ESP_OK || len != sizeof(saved) || saved.magic != kEntitiesMagic) return;
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (saved.count[i] == 0 || saved.count[i] > kEntitiesPerNode) continue;
    RuntimeNode& node = g_nodes[i];
    node.known_entity_count = saved.count[i];
    for (std::uint8_t e = 0; e < saved.count[i]; ++e) {
      const SavedEntity& src = saved.ents[i][e];
      RuntimeEntity& dst = node.known_entities[e];
      dst.id = src.id;
      dst.device_type = static_cast<hubproto::DeviceType>(src.device_type);
      dst.attr_count = src.attr_count;
      for (std::uint8_t a = 0; a < src.attr_count; ++a) {
        dst.attrs[a].attr = src.attrs[a].attr;
        dst.attrs[a].type = static_cast<hubproto::ValueType>(src.attrs[a].type);
        dst.attrs[a].endpoint = src.attrs[a].endpoint;
        dst.attrs[a].cluster = src.attrs[a].cluster;
        dst.attrs[a].path = src.attrs[a].path;
      }
    }
    node.has_known_entities = true;
    ESP_LOGI(kTag, "restoring %u known entity(ies) of Matter node in slot %u",
             static_cast<unsigned>(saved.count[i]), static_cast<unsigned>(i));
  }
}

void load_slots() {
  SavedNodes saved{};
  std::size_t len = sizeof(saved);
  nvs_handle_t handle;
  if (nvs_open(kNodeNamespace, NVS_READONLY, &handle) != ESP_OK) return;
  const esp_err_t err = nvs_get_blob(handle, kNodesKey, &saved, &len);
  nvs_close(handle);
  if (err != ESP_OK || len != sizeof(saved) || saved.magic != kNodesMagic) return;
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (saved.node_id[i] == 0) continue;
    g_nodes[i].used = true;
    g_nodes[i].node_id = saved.node_id[i];
    ESP_LOGI(kTag, "restoring Matter node 0x%016llx in slot %u",
             static_cast<unsigned long long>(saved.node_id[i]), static_cast<unsigned>(i));
  }
  // The entity lists of those nodes, so a device that does not answer right
  // now still shows up in the app (see load_entities).
  load_entities();
  // The operational-address table lives next to the node ids (Step 2). An
  // address survives a brain reboot (so the server image can pick up where
  // the commissioner left off); if the address no longer matches on the next
  // CASE session, UpdatePeerAddress trips us to rewrite the slot.
  load_addrs();
  // An entity slot that already has an address is marked "saved" so a fresh
  // attribute report after boot does not rewrite the same bytes. A new address
  // is detected by comparison, not by this flag.
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (g_addrs.slots[i].used) g_nodes[i].addr_saved = true;
  }
}

// ---- slots -------------------------------------------------------------------------------
int find_slot(std::uint64_t node_id) {
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (g_nodes[i].used && g_nodes[i].node_id == node_id) return static_cast<int>(i);
  }
  return -1;
}

int find_free_slot() {
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (!g_nodes[i].used) return static_cast<int>(i);
  }
  return -1;
}

int reserve_slot(std::uint64_t node_id) {
  int slot = find_slot(node_id);
  if (slot >= 0) return slot;
  slot = find_free_slot();
  if (slot < 0) return -1;
  g_nodes[slot].used = true;
  g_nodes[slot].node_id = node_id;
  g_nodes[slot].entity_count = 0;
  return slot;
}

RuntimeEntity* find_entity(std::uint16_t entity_id, RuntimeNode** node_out) {
  for (auto& node : g_nodes) {
    if (!node.used) continue;
    for (std::uint8_t i = 0; i < node.entity_count; ++i) {
      if (node.entities[i].id == entity_id) {
        if (node_out != nullptr) *node_out = &node;
        return &node.entities[i];
      }
    }
  }
  return nullptr;
}

RuntimeAttr* find_attr(RuntimeEntity& entity, std::uint8_t attr) {
  for (std::uint8_t i = 0; i < entity.attr_count; ++i) {
    if (entity.attrs[i].attr == attr) return &entity.attrs[i];
  }
  return nullptr;
}

RuntimeAttr* find_reported_attr(RuntimeNode& node, std::uint16_t endpoint, std::uint32_t cluster,
                                std::uint32_t path, RuntimeEntity** entity_out) {
  for (std::uint8_t e = 0; e < node.entity_count; ++e) {
    RuntimeEntity& entity = node.entities[e];
    for (std::uint8_t a = 0; a < entity.attr_count; ++a) {
      const RuntimeAttr& attr = entity.attrs[a];
      if (attr.endpoint == endpoint && attr.cluster == cluster && attr.path == path) {
        if (entity_out != nullptr) *entity_out = &entity;
        return &entity.attrs[a];
      }
    }
  }
  return nullptr;
}

// ---- attempts ----------------------------------------------------------------------------
void release_attempt(bool free_slot) {
  if (free_slot && g_attempt_slot >= 0) {
    RuntimeNode& node = g_nodes[g_attempt_slot];
    if (!g_attempt_saved && node.entity_count == 0) {
      node.used = false;
      node.node_id = 0;
    }
  }
  g_attempt_slot = -1;
  g_attempt_saved = false;
  g_pair_node = 0;
  g_attempt_active.store(false);
}

void fail_attempt(hubproto::MatterCode code) {
  release_attempt(true);
  report(hubproto::MatterState::Failed, code, 0);
}

// The device joined our fabric, but nothing on it is something the hub models (a Matter-only
// appliance, an over-the-air updater, …). Release the slot for the next device instead of
// keeping a reservation that would never declare anything; the node itself stays on the CHIP
// fabric until the person removes it (Remove device -> handle_unpair).
//
// Only for a device that has just joined: a node that was already there and worked
// must not be forgotten because one read came back empty (see handle_power_source).
void forget_slot(std::uint8_t slot) {
  if (slot >= kSlots) return;
  g_nodes[slot] = RuntimeNode{};
  save_slots();
  save_entities();  // the node is gone: its entity list goes with it
}

// The node is on the fabric and was there before, but this time its descriptor
// says nothing the hub models — or the read failed altogether.
//
// This is NOT the same as a device that has just joined: that one can be released
// (the person can remove it from the app). This one worked before, so throwing its
// slot away would drop the sensor from the hub *and* from NVS — and nothing would
// ever declare it again, because the bridge only re-declares the slots it still
// holds (republish()). The device would simply vanish from the app.
//
// So the slot is kept, and with it the last entity list that worked: the bridge
// keeps declaring the device the hub already knows, so it stays in the app, and
// the values resume as soon as the device reports them again.
//
// The list that worked is put back into `entities` — that is the list the
// subscription and the incoming reports are matched against, so the device keeps
// working instead of just sitting there.
//
// "modelled" says "do not read this node again for now": the read that just
// failed must not be repeated in a loop (see handle_descriptor). The next
// republish — what a fresh declaration cycle triggers — reads it again.
void keep_slot(std::uint8_t slot) {
  if (slot >= kSlots) return;
  RuntimeNode& node = g_nodes[slot];
  node.modelled = true;
  node.entity_count = 0;
  if (!node.has_known_entities) return;
  for (std::uint8_t e = 0; e < node.known_entity_count; ++e) {
    node.entities[e] = node.known_entities[e];
  }
  node.entity_count = node.known_entity_count;
}

// ---- descriptor read ---------------------------------------------------------------------
void start_descriptor_read(std::uint8_t slot) {
  RuntimeNode& node = g_nodes[slot];
  g_build = DescriptorBuild{};
  g_build.active = true;
  g_build.node_id = node.node_id;
  g_build.slot = slot;

  using chip::app::AttributePathParams;
  using chip::Platform::ScopedMemoryBufferWithSize;

  ScopedMemoryBufferWithSize<AttributePathParams> paths;
  ScopedMemoryBufferWithSize<EventPathParams> events;
  paths.Alloc(2);
  events.Alloc(0);
  if (paths.Get() == nullptr) {
    g_build.active = false;
    ESP_LOGE(kTag, "no memory for the Descriptor read");
    if (g_attempt_active.load()) fail_attempt(hubproto::MatterCode::Failed);
    return;
  }
  paths[0] = AttributePathParams(kDescriptorEndpointWildcard, kDescriptorCluster, kDeviceTypeListAttribute);
  paths[1] = AttributePathParams(kDescriptorEndpointWildcard, kDescriptorCluster, kServerListAttribute);

  auto on_attribute = [](std::uint64_t remote_node,
                         const chip::app::ConcreteDataAttributePath& path,
                         chip::TLV::TLVReader* data, const chip::app::StatusIB& status) {
    if (!g_build.active || remote_node != g_build.node_id || data == nullptr) return;
    if (status.ToChipError() != CHIP_NO_ERROR) return;
    if (path.mClusterId != kDescriptorCluster) return;
    if (path.mAttributeId != kDeviceTypeListAttribute && path.mAttributeId != kServerListAttribute) {
      return;
    }

    DescriptorEndpoint* endpoint = nullptr;
    for (std::uint8_t i = 0; i < g_build.endpoint_count; ++i) {
      if (g_build.endpoints[i].endpoint == path.mEndpointId) {
        endpoint = &g_build.endpoints[i];
        break;
      }
    }
    if (endpoint == nullptr) {
      if (g_build.endpoint_count >= kMaxEndpoints) return;
      endpoint = &g_build.endpoints[g_build.endpoint_count++];
      endpoint->endpoint = path.mEndpointId;
    }

    if (path.mAttributeId == kDeviceTypeListAttribute) {
      using List =
          chip::app::Clusters::Descriptor::Attributes::DeviceTypeList::TypeInfo::DecodableType;
      List list;
      if (chip::app::DataModel::Decode(*data, list) != CHIP_NO_ERROR) return;
      auto it = list.begin();
      while (it.Next() && endpoint->device_type_count < kMaxDeviceTypes) {
        endpoint->device_types[endpoint->device_type_count++] =
            static_cast<std::uint16_t>(it.GetValue().deviceType);
      }
    } else {
      using List = chip::app::Clusters::Descriptor::Attributes::ServerList::TypeInfo::DecodableType;
      List list;
      if (chip::app::DataModel::Decode(*data, list) != CHIP_NO_ERROR) return;
      auto it = list.begin();
      while (it.Next()) {
        const auto cluster = static_cast<std::uint32_t>(it.GetValue());
        // Identify is the blink: remember it here, while every entry is seen,
        // instead of searching `clusters` (which may be truncated).
        if (cluster == core::matter::kIdentifyCluster) endpoint->has_identify = true;
        if (endpoint->cluster_count < kMaxClusters) {
          endpoint->clusters[endpoint->cluster_count++] = cluster;
        }
      }
    }
  };

  auto on_done = [](std::uint64_t remote_node, const ScopedMemoryBufferWithSize<AttributePathParams>&,
                    const ScopedMemoryBufferWithSize<EventPathParams>&) {
    if (!g_build.active || remote_node != g_build.node_id) return;
    g_build.active = false;
    Request req;
    req.op = Op::kDescriptorDone;
    req.node_id = remote_node;
    if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
      ESP_LOGE(kTag, "the request queue is full: the Descriptor result is lost");
    }
  };

  auto on_error = [](std::uint64_t remote_node, CHIP_ERROR error) {
    ESP_LOGW(kTag, "Descriptor read failed: %s", chip::ErrorStr(error));
    if (!g_build.active || remote_node != g_build.node_id) return;
    g_build.active = false;
    Request req;
    req.op = Op::kDescriptorFailed;
    req.node_id = remote_node;
    if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
      ESP_LOGE(kTag, "the request queue is full: the Descriptor failure is lost");
    }
  };

  auto on_connect_failure = [](void*, const chip::ScopedNodeId& peer, CHIP_ERROR error) {
    ESP_LOGW(kTag, "cannot reach Matter node 0x%016llx for its Descriptor: %s",
             static_cast<unsigned long long>(peer.GetNodeId()), chip::ErrorStr(error));
    if (!g_build.active || peer.GetNodeId() != g_build.node_id) return;
    g_build.active = false;
    Request req;
    req.op = Op::kDescriptorFailed;
    req.node_id = peer.GetNodeId();
    if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
      ESP_LOGE(kTag, "the request queue is full: the Descriptor failure is lost");
    }
  };

  auto* cmd = chip::Platform::New<esp_matter::controller::read_command>(
      node.node_id, std::move(paths), std::move(events), on_attribute, on_done, nullptr,
      on_connect_failure, on_error);
  if (cmd == nullptr) {
    g_build.active = false;
    ESP_LOGE(kTag, "no memory for the Descriptor read command");
    if (g_attempt_active.load()) fail_attempt(hubproto::MatterCode::Failed);
    return;
  }

  const esp_err_t err = [&] {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    return cmd->send_command();
  }();
  if (err != ESP_OK) {
    g_build.active = false;
    ESP_LOGE(kTag, "cannot start the Descriptor read: %s", esp_err_to_name(err));
    if (g_attempt_active.load()) fail_attempt(hubproto::MatterCode::Failed);
  }
}

// ---- the Power Source feature map ---------------------------------------------------------
//
// The Descriptor says *which* clusters an endpoint has, but not what the Power Source cluster
// is: the same cluster describes a mains supply (WIRED) and a battery (BAT). The difference
// is the cluster's feature map (attribute 0xFFFD), read per endpoint — so it is a second
// read, once the Descriptor has told us which endpoints have the cluster at all.
void start_power_source_read(std::uint8_t slot) {
  RuntimeNode& node = g_nodes[slot];
  g_build.active = true;
  g_build.node_id = node.node_id;
  g_build.slot = slot;

  using chip::app::AttributePathParams;
  using chip::Platform::ScopedMemoryBufferWithSize;

  // The endpoints that have a Power Source cluster.
  std::uint16_t endpoints[kMaxEndpoints];
  std::size_t count = 0;
  for (std::uint8_t i = 0; i < g_build.endpoint_count; ++i) {
    const DescriptorEndpoint& ep = g_build.endpoints[i];
    bool has_power_source = false;
    for (std::uint8_t c = 0; c < ep.cluster_count; ++c) {
      if (ep.clusters[c] == core::matter::kPowerSource) {
        has_power_source = true;
        break;
      }
    }
    if (has_power_source && count < kMaxEndpoints) endpoints[count++] = ep.endpoint;
  }
  if (count == 0) {
    // Nothing to ask: no endpoint has the cluster, so no endpoint has a battery.
    g_build.active = false;
    Request req;
    req.op = Op::kPowerSourceDone;
    req.node_id = node.node_id;
    xQueueSend(g_queue, &req, 0);
    return;
  }

  ScopedMemoryBufferWithSize<AttributePathParams> paths;
  ScopedMemoryBufferWithSize<EventPathParams> events;
  paths.Alloc(count);
  events.Alloc(0);
  if (paths.Get() == nullptr) {
    g_build.active = false;
    ESP_LOGE(kTag, "no memory for the Power Source read");
    if (g_attempt_active.load()) fail_attempt(hubproto::MatterCode::Failed);
    return;
  }
  for (std::size_t i = 0; i < count; ++i) {
    paths[i] = AttributePathParams(endpoints[i], core::matter::kPowerSource, kFeatureMapAttribute);
  }

  auto on_attribute = [](std::uint64_t remote_node,
                         const chip::app::ConcreteDataAttributePath& path,
                         chip::TLV::TLVReader* data, const chip::app::StatusIB& status) {
    if (!g_build.active || remote_node != g_build.node_id || data == nullptr) return;
    if (status.ToChipError() != CHIP_NO_ERROR) return;
    if (path.mClusterId != core::matter::kPowerSource) return;
    if (path.mAttributeId != kFeatureMapAttribute) return;

    std::uint32_t features = 0;
    if (chip::app::DataModel::Decode(*data, features) != CHIP_NO_ERROR) return;

    for (std::uint8_t i = 0; i < g_build.endpoint_count; ++i) {
      DescriptorEndpoint& ep = g_build.endpoints[i];
      if (ep.endpoint != path.mEndpointId) continue;
      ep.power_source_features = features;
      break;
    }
  };

  auto on_done = [](std::uint64_t remote_node, const ScopedMemoryBufferWithSize<AttributePathParams>&,
                    const ScopedMemoryBufferWithSize<EventPathParams>&) {
    if (!g_build.active || remote_node != g_build.node_id) return;
    g_build.active = false;
    Request req;
    req.op = Op::kPowerSourceDone;
    req.node_id = remote_node;
    if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
      ESP_LOGE(kTag, "the request queue is full: the Power Source result is lost");
    }
  };

  auto on_error = [](std::uint64_t remote_node, CHIP_ERROR error) {
    ESP_LOGW(kTag, "the Power Source feature map read failed: %s", chip::ErrorStr(error));
    if (!g_build.active || remote_node != g_build.node_id) return;
    g_build.active = false;
    Request req;
    req.op = Op::kPowerSourceDone;
    req.node_id = remote_node;
    if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
      ESP_LOGE(kTag, "the request queue is full: the Power Source failure is lost");
    }
  };

  auto on_connect_failure = [](void*, const chip::ScopedNodeId& peer, CHIP_ERROR error) {
    ESP_LOGW(kTag, "cannot reach Matter node 0x%016llx for its Power Source: %s",
             static_cast<unsigned long long>(peer.GetNodeId()), chip::ErrorStr(error));
    if (!g_build.active || peer.GetNodeId() != g_build.node_id) return;
    g_build.active = false;
    Request req;
    req.op = Op::kPowerSourceDone;
    req.node_id = peer.GetNodeId();
    if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
      ESP_LOGE(kTag, "the request queue is full: the Power Source failure is lost");
    }
  };

  auto* cmd = chip::Platform::New<esp_matter::controller::read_command>(
      node.node_id, std::move(paths), std::move(events), on_attribute, on_done, nullptr,
      on_connect_failure, on_error);
  if (cmd == nullptr) {
    g_build.active = false;
    ESP_LOGE(kTag, "no memory for the Power Source read command");
    if (g_attempt_active.load()) fail_attempt(hubproto::MatterCode::Failed);
    return;
  }

  const esp_err_t err = [&] {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    return cmd->send_command();
  }();
  if (err != ESP_OK) {
    g_build.active = false;
    ESP_LOGE(kTag, "cannot start the Power Source read: %s", esp_err_to_name(err));
    if (g_attempt_active.load()) fail_attempt(hubproto::MatterCode::Failed);
  }
}

// ---- subscription ------------------------------------------------------------------------
void on_attribute_report(std::uint64_t node_id, const chip::app::ConcreteDataAttributePath& path,
                         chip::TLV::TLVReader* data, const chip::app::StatusIB& status) {
  if (data == nullptr || status.ToChipError() != CHIP_NO_ERROR) return;

  Request req;
  req.op = Op::kAttribute;
  req.node_id = node_id;
  req.endpoint = path.mEndpointId;
  req.cluster = path.mClusterId;
  req.path = path.mAttributeId;

  const chip::TLV::TLVType type = data->GetType();
  if (type == chip::TLV::kTLVType_Boolean) {
    req.kind = 1;
    if (data->Get(req.boolean) != CHIP_NO_ERROR) return;
  } else if (type == chip::TLV::kTLVType_SignedInteger) {
    req.kind = 2;
    if (data->Get(req.signed_value) != CHIP_NO_ERROR) return;
  } else if (type == chip::TLV::kTLVType_UnsignedInteger) {
    req.kind = 3;
    if (data->Get(req.unsigned_value) != CHIP_NO_ERROR) return;
  } else {
    return;
  }

  // A full queue means a slow worker, not a lost subscription: the next report (or the
  // next read) brings the same value again.
  if (xQueueSend(g_queue, &req, 0) != pdTRUE) {
    ESP_LOGW(kTag, "attribute report dropped: the request queue is full");
  }
}

void subscribe_node(RuntimeNode& node) {
  using chip::app::AttributePathParams;
  using chip::app::EventPathParams;
  using chip::Platform::ScopedMemoryBufferWithSize;

  std::size_t count = 0;
  for (std::uint8_t e = 0; e < node.entity_count; ++e) count += node.entities[e].attr_count;
  if (count == 0) return;

  ScopedMemoryBufferWithSize<AttributePathParams> paths;
  ScopedMemoryBufferWithSize<EventPathParams> events;
  paths.Alloc(count);
  if (paths.Get() == nullptr) {
    ESP_LOGE(kTag, "no memory for the subscription paths");
    return;
  }
  std::size_t n = 0;
  for (std::uint8_t e = 0; e < node.entity_count; ++e) {
    for (std::uint8_t a = 0; a < node.entities[e].attr_count; ++a) {
      const RuntimeAttr& attr = node.entities[e].attrs[a];
      paths[n++] = AttributePathParams(attr.endpoint, attr.cluster, attr.path);
    }
  }

  auto on_terminated = [](std::uint64_t remote_node, std::uint32_t subscription_id) {
    ESP_LOGW(kTag, "subscription 0x%08x to node 0x%016llx ended", subscription_id,
             static_cast<unsigned long long>(remote_node));
  };
  auto on_connect_failure = [](void*, const chip::ScopedNodeId& peer, CHIP_ERROR error) {
    ESP_LOGW(kTag, "cannot subscribe to Matter node 0x%016llx: %s",
             static_cast<unsigned long long>(peer.GetNodeId()), chip::ErrorStr(error));
  };

  auto* cmd = chip::Platform::New<esp_matter::controller::subscribe_command>(
      node.node_id, std::move(paths), std::move(events), /*min_interval=*/1,
      /*max_interval=*/60, /*auto_resubscribe=*/true, on_attribute_report, nullptr, nullptr,
      +on_terminated, +on_connect_failure, /*keep_subscription=*/true);
  if (cmd == nullptr) {
    ESP_LOGE(kTag, "no memory for the subscription command");
    return;
  }
  const esp_err_t err = [&] {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    return cmd->send_command();
  }();
  if (err != ESP_OK) ESP_LOGE(kTag, "cannot subscribe: %s", esp_err_to_name(err));
}

// ---- what a completed descriptor means ---------------------------------------------------
// Save the node's operational address (Step 2). Defined below, next to the
// other address handling.
void persist_operational_address(std::uint64_t node_id, std::size_t slot);

void handle_descriptor(bool ok) {
  const bool attempt = g_attempt_active.load();
  if (!ok || g_build.endpoint_count == 0) {
    ESP_LOGW(kTag, "node 0x%016llx did not describe itself",
             static_cast<unsigned long long>(g_build.node_id));
    if (attempt) {
      // The device joined our fabric but we cannot model it. The slot is saved (that
      // happened when the commissioning succeeded), so the next boot tries again instead
      // of leaving an invisible node behind.
      release_attempt(false);
      report(hubproto::MatterState::Failed, hubproto::MatterCode::Failed, 0);
    } else {
      // The node stays in the table and keeps its last known entities (the device
      // is simply not answering), but it must not be picked again right away:
      // start_next_restore() would take the very same slot, read it again, fail
      // again — an endless loop that keeps the worker busy and never lets the
      // other nodes be read.
      //
      // "modelled" says "do not read this node again for now". It is cleared by
      // the next republish (which is what a fresh declaration cycle triggers), so
      // the device is tried again when the hub next talks to it.
      if (g_build.slot < kSlots) g_nodes[g_build.slot].modelled = true;
      Request req;
      req.op = Op::kRestoreNext;
      xQueueSend(g_queue, &req, 0);
    }
    return;
  }

  // The Descriptor says which clusters an endpoint has; the Power Source's feature map says
  // whether that cluster is a battery or a mains supply. Read it before the plan is built,
  // so the battery attribute is there only for a device that really has a battery.
  //
  // Reading the Descriptor means the CASE session to this node is up, so this
  // is the moment to remember where the device lives (Step 2): the server
  // image needs that address to subscribe to the device once the commissioner
  // swaps back, and the server image's resolver cannot find a Thread device
  // on its own. Waiting for the first *attribute report* (the other place this
  // is done) is too late: a sleepy sensor may not report for minutes, and the
  // commissioner goes home long before that.
  persist_operational_address(g_build.node_id, g_build.slot);
  start_power_source_read(g_build.slot);
}

// The Power Source feature maps are in g_build: build the plan and publish the entities.
void handle_power_source() {
  const bool attempt = g_attempt_active.load();

  core::matter::EndpointView views[kMaxEndpoints];
  for (std::uint8_t i = 0; i < g_build.endpoint_count; ++i) {
    views[i].endpoint_id = g_build.endpoints[i].endpoint;
    views[i].device_types = g_build.endpoints[i].device_types;
    views[i].device_type_count = g_build.endpoints[i].device_type_count;
    views[i].clusters = g_build.endpoints[i].clusters;
    views[i].cluster_count = g_build.endpoints[i].cluster_count;
    views[i].power_source_features = g_build.endpoints[i].power_source_features;
  }

  // The hub's own Matter accessory (the bridge on the co-processor) is not a
  // foreign device: its bridged endpoints are mirrors of the registry entities
  // the hub already has (0x01xx…). Modelling them again would show every
  // device twice in the app and take the entity id of a real Matter device.
  // Its aggregator endpoint (device type 0x000E) is the tell.
  constexpr std::uint16_t kMatterAggregatorDeviceType = 0x000E;
  for (std::uint8_t i = 0; i < g_build.endpoint_count; ++i) {
    for (std::uint8_t t = 0; t < g_build.endpoints[i].device_type_count; ++t) {
      if (g_build.endpoints[i].device_types[t] != kMatterAggregatorDeviceType) continue;
      RuntimeNode& hub_bridge = g_nodes[g_build.slot];
      hub_bridge.entity_count = 0;
      hub_bridge.modelled = true;
      ESP_LOGI(kTag,
               "node 0x%016llx is the hub's own Matter bridge: its parts mirror the registry "
               "entities, nothing to model",
               static_cast<unsigned long long>(g_build.node_id));
      publish_declare_end();
      if (attempt) {
        g_attempt_active.store(false);
        g_attempt_slot = -1;
        g_attempt_saved = false;
        g_pair_node = 0;
        report(hubproto::MatterState::Done, hubproto::MatterCode::Ok, 0);
      }
      Request next{Op::kRestoreNext};
      xQueueSend(g_queue, &next, 0);
      return;
    }
  }

  const core::matter::NodePlan plan =
      core::matter::plan_node(views, g_build.endpoint_count);
  if (!plan.known) {
    ESP_LOGW(kTag, "node 0x%016llx has nothing the hub models",
             static_cast<unsigned long long>(g_build.node_id));
    // What to do with the node: a device that has just joined can be released;
    // a node that was already there is kept, so it comes back when it answers
    // (core::matter::verdict_for decides, and the core test covers it).
    const core::matter::NodeVerdict verdict =
        core::matter::verdict_for(attempt, g_nodes[g_build.slot].has_known_entities);
    if (verdict == core::matter::NodeVerdict::kForget) {
      forget_slot(g_build.slot);
      if (attempt) {
        release_attempt(false);
        report(hubproto::MatterState::Failed, hubproto::MatterCode::Unsupported, 0);
      } else {
        Request req{Op::kRestoreNext};
        xQueueSend(g_queue, &req, 0);
      }
    } else {
      keep_slot(g_build.slot);
      ESP_LOGW(kTag, "node 0x%016llx is kept: the hub will try it again",
               static_cast<unsigned long long>(g_build.node_id));
      Request req{Op::kRestoreNext};
      xQueueSend(g_queue, &req, 0);
    }
    return;
  }

  RuntimeNode& node = g_nodes[g_build.slot];
  node.entity_count = 0;
  node.modelled = true;
  // Where the Identify cluster lives: the first endpoint whose *server* list
  // has it. A device without it cannot be told to blink, and the hub says so
  // instead of sending a command into the void.
  node.has_identify = false;
  node.identify_endpoint = 0;
  for (std::uint8_t i = 0; i < g_build.endpoint_count; ++i) {
    const DescriptorEndpoint& ep = g_build.endpoints[i];
    if (!ep.has_identify) continue;
    node.has_identify = true;
    node.identify_endpoint = ep.endpoint;
    break;
  }
  for (std::uint8_t e = 0; e < plan.entity_count; ++e) {
    RuntimeEntity& entity = node.entities[e];
    // The entity ids live in one space (0x0300…), but the two paths that
    // create them number their slots independently: a node commissioned in
    // this session and a node restored from NVS can land on the same id.
    // So take the first free id instead of a computed one.
    std::uint16_t id = static_cast<std::uint16_t>(kFirstEntityId + g_build.slot * kEntitiesPerNode + e);
    for (std::uint16_t probe = 0; probe < 0x0100; ++probe) {
      if (find_entity(id, nullptr) == nullptr) break;
      ++id;
    }
    entity.id = id;
    entity.device_type = plan.entities[e].device_type;
    entity.attr_count = plan.entities[e].attr_count;
    for (std::uint8_t a = 0; a < entity.attr_count; ++a) {
      const core::matter::NodeAttr& src = plan.entities[e].attrs[a];
      entity.attrs[a] = RuntimeAttr{src.attr, src.type, src.endpoint, src.cluster, src.path};
    }
    node.entity_count = static_cast<std::uint8_t>(e + 1);
  }

  // This is the entity list that works: remember it, so a later republish can
  // declare the device even when the device does not answer right now.
  node.known_entity_count = node.entity_count;
  for (std::uint8_t e = 0; e < node.entity_count; ++e) {
    node.known_entities[e] = node.entities[e];
  }
  node.has_known_entities = node.entity_count > 0;
  // It survives a reboot too, so a device that is asleep when the hub restarts
  // is still in the app afterwards.
  save_entities();

  for (std::uint8_t e = 0; e < node.entity_count; ++e) publish_declare(node.entities[e]);
  publish_declare_end();
  subscribe_node(node);

  ESP_LOGI(kTag, "node 0x%016llx -> %u entities, first 0x%04x",
           static_cast<unsigned long long>(node.node_id), static_cast<unsigned>(node.entity_count),
           static_cast<unsigned>(node.entities[0].id));

  if (attempt) {
    g_attempt_active.store(false);
    g_attempt_slot = -1;
    g_attempt_saved = false;
    g_pair_node = 0;
    report(hubproto::MatterState::Done, hubproto::MatterCode::Ok, node.entities[0].id);
  }
  Request req{Op::kRestoreNext};
  xQueueSend(g_queue, &req, 0);
}

void start_next_restore() {
  if (g_attempt_active.load()) return;
  if (g_build.active) return;
  for (std::size_t i = 0; i < kSlots; ++i) {
    // "modelled" and not "entity_count == 0": the hub's own Matter bridge has
    // no entities of its own (its parts mirror the registry entities) and must
    // not be read again and again.
    if (g_nodes[i].used && g_nodes[i].node_id != 0 && !g_nodes[i].modelled) {
      start_descriptor_read(static_cast<std::uint8_t>(i));
      return;
    }
  }
}

// ---- commands from the hub core ----------------------------------------------------------
// Make a device identify itself: the Identify command on the endpoint that has
// the cluster. This is the Matter way of saying "the device you are looking
// for is this one" — a LED blinks, a display shows something.
void handle_identify(const Request& req) {
  RuntimeNode* node = nullptr;
  for (auto& n : g_nodes) {
    if (!n.used) continue;
    for (std::uint8_t i = 0; i < n.entity_count; ++i) {
      if (n.entities[i].id == req.entity) {
        node = &n;
        break;
      }
    }
    if (node != nullptr) break;
  }
  if (node == nullptr) {
    ESP_LOGW(kTag, "identify: entity 0x%04x is not a Matter device",
             static_cast<unsigned>(req.entity));
    return;
  }
  if (!node->has_identify) {
    ESP_LOGW(kTag, "identify: the device 0x%016llx has no Identify cluster",
             static_cast<unsigned long long>(node->node_id));
    return;
  }

  core::matter::WritePlan plan = core::matter::to_matter_identify(req.seconds);
  plan.endpoint = node->identify_endpoint;

  char json[32] = {};
  std::snprintf(json, sizeof(json), "{\"0\":U16:%u}", static_cast<unsigned>(req.seconds));

  esp_err_t err = ESP_FAIL;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    err = esp_matter::controller::send_invoke_cluster_command(
        node->node_id, plan.endpoint, plan.cluster, plan.id, json);
  }
  if (err == ESP_OK) {
    ESP_LOGI(kTag, "identify: entity 0x%04x -> node 0x%016llx endpoint %u for %u s",
             static_cast<unsigned>(req.entity), static_cast<unsigned long long>(node->node_id),
             static_cast<unsigned>(plan.endpoint), static_cast<unsigned>(req.seconds));
  } else {
    ESP_LOGW(kTag, "identify: entity 0x%04x did not reach node 0x%016llx: %s",
             static_cast<unsigned>(req.entity), static_cast<unsigned long long>(node->node_id),
             esp_err_to_name(err));
  }
}

// Take a device out of the fabric (the app's Remove device). Every entity of the node gets
// an UNDECLARE: the core forgets them — the pseudo-chip must not wait for a HELLO, because
// unlike a co-processor it has nothing to re-announce with — and the Thread co-processor
// drops the bridged endpoints, so Apple Home does not keep a ghost accessory. This happens
// before CHIP is asked to unpair: the hub's own state must not wait for a device that may
// already be offline or factory reset.
void handle_unpair(const Request& req) {
  RuntimeNode* node = nullptr;
  if (find_entity(req.entity, &node) == nullptr || node == nullptr) {
    ESP_LOGW(kTag, "unpair: entity 0x%04x is not a Matter device",
             static_cast<unsigned>(req.entity));
    return;
  }
  const std::uint64_t node_id = node->node_id;
  const std::uint8_t entity_count = node->entity_count;
  for (std::uint8_t e = 0; e < entity_count; ++e) {
    const hubproto::Header h = header(hubproto::MsgType::Undeclare, node->entities[e].id);
    publish(h, nullptr, 0);
    publish_mirror(h, nullptr, 0);
  }
  // Forget the node: its entity ids are handed to the next device that joins, so a
  // restored node would be a different one.
  for (std::size_t i = 0; i < kSlots; ++i) {
    if (g_nodes[i].used && g_nodes[i].node_id == node_id) {
      g_nodes[i] = RuntimeNode{};
      // Step 2: a vacated slot must not keep the last device's address, or
      // the server image would try to subscribe to a device that is no longer
      // on the fabric.
      g_addrs.slots[i] = core::matter::SavedAddr{};
      break;
    }
  }
  save_slots();
  save_entities();  // the device is gone: its entity list goes with it
  save_addrs();     // the operational address of the gone device, too

  auto& client = esp_matter::controller::matter_controller_client::get_instance();
  auto* commissioner = client.get_commissioner();
  if (commissioner == nullptr) {
    ESP_LOGW(kTag, "unpair: no commissioner, node 0x%016llx stays on the fabric",
             static_cast<unsigned long long>(node_id));
    return;
  }
  CHIP_ERROR err;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    err = commissioner->UnpairDevice(node_id);
  }
  // Asynchronous: CHIP sends RemoveFabric and drops the session on its own task. The
  // hub is already clean either way, which is what the person sees.
  ESP_LOGI(kTag, "unpair: node 0x%016llx, %u entities, fabric removal %s",
           static_cast<unsigned long long>(node_id), static_cast<unsigned>(entity_count),
           err == CHIP_NO_ERROR ? "sent" : chip::ErrorStr(err));
}

void handle_command(const Request& req) {
  RuntimeNode* node = nullptr;
  RuntimeEntity* entity = nullptr;
  const std::uint16_t entity_id =
      static_cast<std::uint16_t>(req.bytes[0] | (static_cast<std::uint16_t>(req.bytes[1]) << 8));
  const std::uint8_t attr_id = req.bytes[2];

  // Present only when the entity is ours; find_entity() returns it without the owner.
  for (auto& n : g_nodes) {
    if (!n.used) continue;
    for (std::uint8_t i = 0; i < n.entity_count; ++i) {
      if (n.entities[i].id == entity_id) {
        node = &n;
        entity = &n.entities[i];
        break;
      }
    }
    if (entity != nullptr) break;
  }
  if (entity == nullptr) {
    publish_ack(req.seq, entity_id, hubproto::CmdAckStatus::Unsupported);
    return;
  }
  RuntimeAttr* attr = find_attr(*entity, attr_id);
  if (attr == nullptr) {
    publish_ack(req.seq, entity_id, hubproto::CmdAckStatus::Unsupported);
    return;
  }

  hubproto::Value value{};
  if (!hubproto::read_value(req.bytes + 3, static_cast<std::size_t>(req.len) - 3,
                            attr->type, value)) {
    publish_ack(req.seq, entity_id, hubproto::CmdAckStatus::Fail);
    return;
  }
  const core::matter::WritePlan plan = core::matter::to_matter(attr_id, value, attr->endpoint);
  if (!plan.ok()) {
    publish_ack(req.seq, entity_id, hubproto::CmdAckStatus::Unsupported);
    return;
  }

  char json[96] = {};
  std::size_t used = 0;
  used += static_cast<std::size_t>(std::snprintf(json + used, sizeof(json) - used, "{"));
  for (std::uint8_t i = 0; i < plan.field_count; ++i) {
    const core::matter::MatterField& f = plan.fields[i];
    used += static_cast<std::size_t>(
        std::snprintf(json + used, sizeof(json) - used, "%s\"%u:", i == 0 ? "" : ",", f.tag));
    switch (f.value.type) {
      case hubproto::ValueType::Bool:
        used += static_cast<std::size_t>(std::snprintf(
            json + used, sizeof(json) - used, "BOOL\":%s", f.value.as_bool() ? "true" : "false"));
        break;
      case hubproto::ValueType::U8:
        used += static_cast<std::size_t>(std::snprintf(
            json + used, sizeof(json) - used, "U8\":%u", static_cast<unsigned>(f.value.as_u8())));
        break;
      case hubproto::ValueType::U16:
        used += static_cast<std::size_t>(std::snprintf(
            json + used, sizeof(json) - used, "U16\":%u", static_cast<unsigned>(f.value.as_u16())));
        break;
      case hubproto::ValueType::I16:
        used += static_cast<std::size_t>(std::snprintf(
            json + used, sizeof(json) - used, "I16\":%d", static_cast<int>(f.value.as_i16())));
        break;
      default:
        publish_ack(req.seq, entity_id, hubproto::CmdAckStatus::Unsupported);
        return;
    }
  }
  std::snprintf(json + used, sizeof(json) - used, "}");

  esp_err_t err = ESP_FAIL;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    if (plan.kind == core::matter::SendKind::kInvoke) {
      err = esp_matter::controller::send_invoke_cluster_command(
          node->node_id, plan.endpoint, plan.cluster, plan.id, json);
    } else {
      err = esp_matter::controller::send_write_attr_command(
          node->node_id, plan.endpoint, plan.cluster, plan.id, json);
    }
  }
  if (err != ESP_OK) {
    ESP_LOGW(kTag, "entity 0x%04x attr 0x%02x did not reach node 0x%016llx: %s",
             static_cast<unsigned>(entity_id), static_cast<unsigned>(attr_id),
             static_cast<unsigned long long>(node->node_id), esp_err_to_name(err));
  }
  publish_ack(req.seq, entity_id,
              err == ESP_OK ? hubproto::CmdAckStatus::Ok : hubproto::CmdAckStatus::Fail);
}

// ---- attribute reports -------------------------------------------------------------------
// Step 2: remember the operational address of a node so the server image can
// subscribe to it after a brain reboot (the commissioner image has gone with
// the swap, and the server image's DNS-SD stack cannot look up a Thread device
// — it answers in "local" for Apple Home). Called from handle_attribute after
// the first report of each node per boot: that is the earliest moment the
// CASE session cache in CASESessionManager is guaranteed to have an address.
// A rewrite is cheap unless the address really changed — the comparison is
// done against the cache in g_addrs rather than against NVS, so NVS is
// touched at most once per CASE session.
void persist_operational_address(std::uint64_t node_id, std::size_t slot) {
  if (slot >= kSlots) return;

  auto& client = esp_matter::controller::matter_controller_client::get_instance();
  auto* commissioner = client.get_commissioner();
  if (commissioner == nullptr) return;
  if (commissioner->CASESessionMgr() == nullptr) return;

  chip::Transport::PeerAddress peer;
  const chip::FabricIndex fi = commissioner->GetFabricIndex();
  CHIP_ERROR err;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    err = commissioner->CASESessionMgr()->GetPeerAddress(
        chip::ScopedNodeId(node_id, fi), peer);
  }
  if (err != CHIP_NO_ERROR) {
    // No CASE address yet: the report may have come through MRP before the
    // session's address was cached. The next report trips us again.
    ESP_LOGD(kTag, "no operational address for node 0x%016llx yet: %s",
             static_cast<unsigned long long>(node_id), chip::ErrorStr(err));
    return;
  }

  std::uint8_t raw[core::matter::kIpv6Len] = {};
  std::uint8_t* p = raw;
  peer.GetIPAddress().WriteAddress(p);
  const std::uint16_t port = peer.GetPort();

  core::matter::SavedAddr& dst = g_addrs.slots[slot];
  const bool same = dst.used && dst.port == port &&
                    std::memcmp(dst.ipv6, raw, core::matter::kIpv6Len) == 0;
  if (same) {
    // Nothing to persist — mark the runtime flag so we stop coming back here.
    g_nodes[slot].addr_saved = true;
    return;
  }
  dst.used = true;
  dst.port = port;
  std::memcpy(dst.ipv6, raw, core::matter::kIpv6Len);
  save_addrs();
  g_nodes[slot].addr_saved = true;
  ESP_LOGI(kTag,
           "saved the operational address of node 0x%016llx (slot %u, port %u)",
           static_cast<unsigned long long>(node_id),
           static_cast<unsigned>(slot), static_cast<unsigned>(port));
}

void handle_attribute(const Request& req) {
  for (std::size_t i = 0; i < kSlots; ++i) {
    RuntimeNode& node = g_nodes[i];
    if (!node.used || node.node_id != req.node_id) continue;
    RuntimeEntity* entity = nullptr;
    RuntimeAttr* attr =
        find_reported_attr(node, req.endpoint, req.cluster, req.path, &entity);
    if (attr == nullptr || entity == nullptr) return;

    core::matter::MatterValue mv;
    if (req.kind == 1) {
      mv.boolean = req.boolean;
    } else if (req.kind == 2) {
      mv.signed_int = req.signed_value;
    } else {
      mv.unsigned_int = req.unsigned_value;
    }
    hubproto::Value value{};
    if (!core::matter::to_hub(attr->attr, mv, value)) return;
    publish_state(entity->id, attr->attr, value);
    // Step 2: remember where this node lives on the Thread mesh. The first
    // successful report per boot is the earliest moment we can — the CASE
    // session cache has the peer address by now.
    if (!node.addr_saved) persist_operational_address(req.node_id, i);
    return;
  }
}

// ---- commissioning -----------------------------------------------------------------------
void abort_pairing_locked() {
  auto& client = esp_matter::controller::matter_controller_client::get_instance();
  auto* commissioner = client.get_commissioner();
  if (commissioner == nullptr) return;
  if (commissioner->GetPairingDelegate() == nullptr) return;
  if (g_pair_node != 0) {
    const CHIP_ERROR err = commissioner->StopPairing(g_pair_node);
    ESP_LOGI(kTag, "stopped the previous pairing: %s", chip::ErrorStr(err));
  }
  commissioner->RegisterPairingDelegate(nullptr);
}

void on_pase_complete(CHIP_ERROR error) {
  if (error == CHIP_NO_ERROR) {
    report(hubproto::MatterState::Commissioning, hubproto::MatterCode::Ok, 0);
    return;
  }
  // The handshake failed. This has to be reported, not just logged: CHIP calls
  // OnPairingComplete() for *every* way the PASE session can end without one,
  // and the most common one here is the BLE scan running out of time without
  // the device ever answering (the scan window is 60 s, and the device only
  // advertises while it is in its commissioning mode).
  //
  // Without this the brain never hears that the attempt is over: it keeps
  // the state "scanning" and the app sits on "Looking for the device..." until
  // the brain's own inactivity limit expires — three minutes of silence for
  // something that was decided in one.
  ESP_LOGW(kTag, "PASE failed: %s", chip::ErrorStr(error));
  Request req;
  req.op = Op::kPaseFailed;
  req.code = (error == CHIP_ERROR_TIMEOUT) ? static_cast<std::uint8_t>(hubproto::MatterCode::Timeout)
                                           : static_cast<std::uint8_t>(hubproto::MatterCode::NoDevice);
  if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
    ESP_LOGE(kTag, "the request queue is full: cannot report the failed PASE");
  }
}

void on_commissioned(chip::ScopedNodeId peer) {
  Request req;
  req.op = Op::kCommissioned;
  req.node_id = peer.GetNodeId();
  if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
    ESP_LOGE(kTag, "the request queue is full: cannot finish the commissioning");
  }
}

void on_commission_failed(chip::ScopedNodeId peer, CHIP_ERROR error,
                          chip::Controller::CommissioningStage stage,
                          std::optional<chip::Credentials::AttestationVerificationResult> extra) {
  (void)peer;
  (void)stage;
  (void)extra;
  ESP_LOGW(kTag, "commissioning failed: %s", chip::ErrorStr(error));
  Request req;
  req.op = Op::kCommissionFailed;
  req.code = (error == CHIP_ERROR_TIMEOUT) ? static_cast<std::uint8_t>(hubproto::MatterCode::Timeout)
                                           : static_cast<std::uint8_t>(hubproto::MatterCode::Failed);
  if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
    ESP_LOGE(kTag, "the request queue is full: cannot report the commissioning failure");
  }
}

void set_callbacks() {
  esp_matter::controller::pairing_command_callbacks_t callbacks{};
  callbacks.pase_callback = &on_pase_complete;
  callbacks.commissioning_success_callback = &on_commissioned;
  callbacks.commissioning_failure_callback = &on_commission_failed;
  callbacks.unpair_complete_callback = nullptr;
  esp_matter::controller::pairing_command::get_instance().set_callbacks(callbacks);
}

// The SDK's opener only fires this on success (OpenCommissioningWindow invoke accepted
// and the manual code is computed from its own random PIN + salt). A failure path —
// device offline, invoke refused — only logs; the worker's own deadline covers it.
void on_share_manual_code(const char* code) {
  Request req;
  req.op = Op::kShareResult;
  const std::size_t max = sizeof(req.bytes) - 1;
  const std::size_t n = std::strlen(code) > max ? max : std::strlen(code);
  std::memcpy(req.bytes, code, n);
  req.bytes[n] = '\0';
  req.len = static_cast<std::uint8_t>(n);
  if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
    ESP_LOGE(kTag, "the request queue is full: cannot deliver the share code");
  }
}

void start_share(const Request& req) {
  const std::uint64_t node_id = req.node_id;
  const std::uint16_t timeout_s = static_cast<std::uint16_t>(req.pincode);  // u32 slot reused

  // Enhanced Commissioning: the SDK generates a random passcode + salt, invokes
  // OpenCommissioningWindow on the device, and calls on_share_manual_code with the
  // 11-digit manual code the user types into the other admin. The discriminator
  // is random too — a predictable one would leak which device is in pairing mode.
  std::uint16_t disc = static_cast<std::uint16_t>(esp_random() & 0x0FFFU);
  if (disc == 0) disc = 1;

  // Matter Spec v1.4 §5.1.1.2: PBKDF2 iteration count is 1000..100000. 1000 is the
  // minimum and is what every mainstream admin uses; the chip has no cycles to spare.
  constexpr std::uint32_t kIterations = 1000;
  // Timed invoke: Admin Commissioning's OpenCommissioningWindow is a timed-invoke
  // command. 10 s matches esp-matter's own examples.
  constexpr std::uint16_t kTimedInvokeMs = 10000;

  esp_err_t err;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    err = esp_matter::controller::commissioning_window_opener::get_instance()
              .send_open_commissioning_window_command(node_id, /*is_enhanced=*/true,
                                                     timeout_s, kIterations, disc,
                                                     kTimedInvokeMs);
  }
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "cannot open commissioning window on node 0x%016llx: %s",
             static_cast<unsigned long long>(node_id), esp_err_to_name(err));
    if (g_share_fn != nullptr) {
      g_share_fn(g_share_ctx, g_share_entity, nullptr, "cannot open window");
    }
    g_share_active.store(false);
    g_share_entity = 0;
  } else {
    ESP_LOGI(kTag,
             "opening commissioning window on node 0x%016llx (entity 0x%04x), timeout %u s",
             static_cast<unsigned long long>(node_id), static_cast<unsigned>(g_share_entity),
             static_cast<unsigned>(timeout_s));
  }
}

void handle_share_result(const Request& req) {
  if (!g_share_active.load()) return;  // cancelled / unexpected callback
  if (g_share_fn != nullptr) {
    g_share_fn(g_share_ctx, g_share_entity, reinterpret_cast<const char*>(req.bytes), nullptr);
  }
  g_share_active.store(false);
  g_share_entity = 0;
}

void start_attempt(Request& req) {
  ESP_LOGI(kTag, "commissioning: %s", req.op == Op::kCommissionQr ? "QR payload"
                                    : req.op == Op::kCommissionPin ? "passcode + discriminator"
                                                                   : "pairing code");

  std::uint64_t node_id = req.node_id;
  if (req.op == Op::kCommissionQr) {
    const int slot = find_free_slot();
    if (slot < 0) {
      release_attempt(false);
      report(hubproto::MatterState::Failed, hubproto::MatterCode::Busy, 0);
      return;
    }
    node_id = kNodeIdBase + static_cast<std::uint64_t>(slot) + 1;
  } else if (node_id == 0) {
    release_attempt(false);
    report(hubproto::MatterState::Failed, hubproto::MatterCode::BadPayload, 0);
    return;
  }

  const int slot = reserve_slot(node_id);
  if (slot < 0) {
    release_attempt(false);
    report(hubproto::MatterState::Failed, hubproto::MatterCode::Busy, 0);
    return;
  }
  g_attempt_slot = slot;
  g_attempt_saved = false;
  g_pair_node = node_id;

  core::matter::Onboarding onboarding;
  if (req.op == Op::kCommissionQr) {
    onboarding = core::matter::parse_onboarding_bytes(req.bytes, req.len);
    if (!onboarding.valid) {
      fail_attempt(hubproto::MatterCode::BadPayload);
      return;
    }
  }

  report(hubproto::MatterState::Scanning, hubproto::MatterCode::Ok, 0);

  // A Thread device needs the network of the co-processor that has the radio. Fetch it
  // before taking the CHIP lock: the answer arrives on the UART task and needs the bus.
  //
  // The buffer is static, not on the stack: CHIP keeps the pointer for the whole
  // commissioning (minutes), and this task is the only reader/writer of it — the next
  // attempt cannot start before this one has reported its end.
  static std::uint8_t dataset[hubproto::kThreadDatasetMax];
  std::size_t dataset_len = 0;
  bool want_dataset = true;
  if (req.op == Op::kCommissionPin) want_dataset = (req.len != 0);   // console's "with dataset"
  if (req.op == Op::kCommissionCode) want_dataset = (req.kind != 0);
  bool have_dataset = false;
  if (g_dataset != nullptr && want_dataset) {
    // The dataset is waited for (the co-processor's Thread network comes up a
    // moment after the boot), so a "no" here means the network really is not
    // there.
    //
    // And then it is fatal: pairing_ble_thread() hands the dataset to the
    // device, and a device that gets an empty one accepts the handshake and
    // refuses the network at the ThreadNetworkSetup step. That is a
    // three-minute BLE scan ending in "the device did not answer" — for a
    // device that answered perfectly well. Better to stop here, where the
    // reason is still visible.
    have_dataset = g_dataset(g_ctx, dataset, sizeof(dataset), dataset_len, kDatasetWaitMs);
    if (have_dataset) {
      ESP_LOGI(kTag, "using the co-processor's Thread dataset (%u bytes)",
               static_cast<unsigned>(dataset_len));
    } else {
      ESP_LOGE(kTag, "no Thread dataset: the device would refuse the network — not starting");
      fail_attempt(hubproto::MatterCode::Failed);
      return;
    }
  }

  esp_err_t err = ESP_FAIL;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    abort_pairing_locked();
    set_callbacks();
    switch (req.op) {
      case Op::kCommissionQr:
        err = esp_matter::controller::pairing_ble_thread(
            node_id, onboarding.passcode, onboarding.discriminator, dataset,
            static_cast<std::uint8_t>(have_dataset ? dataset_len : 0));
        break;
      case Op::kCommissionPin:
        err = esp_matter::controller::pairing_ble_thread(
            node_id, req.pincode, req.discriminator, dataset,
            static_cast<std::uint8_t>(have_dataset ? dataset_len : 0));
        break;
      case Op::kCommissionCode:
        err = have_dataset
                  ? esp_matter::controller::pairing_code_thread(
                        node_id, reinterpret_cast<const char*>(req.bytes), dataset,
                        static_cast<std::uint8_t>(dataset_len))
                  : esp_matter::controller::pairing_code(
                        node_id, reinterpret_cast<const char*>(req.bytes));
        break;
      default:
        break;
    }
  }
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "cannot start the commissioning: %s", esp_err_to_name(err));
    {
      esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
      abort_pairing_locked();
    }
    fail_attempt(hubproto::MatterCode::Failed);
  }
}

void handle_commissioned(std::uint64_t node_id) {
  int slot = find_slot(node_id);
  if (slot < 0) slot = reserve_slot(node_id);
  if (slot < 0) {
    ESP_LOGE(kTag, "no free slot for node 0x%016llx", static_cast<unsigned long long>(node_id));
    release_attempt(false);
    report(hubproto::MatterState::Failed, hubproto::MatterCode::Busy, 0);
    return;
  }
  g_attempt_slot = slot;
  g_attempt_saved = true;
  save_slots();
  report(hubproto::MatterState::Adding, hubproto::MatterCode::Ok, 0);
  start_descriptor_read(static_cast<std::uint8_t>(slot));
}

// ---- the worker --------------------------------------------------------------------------
void worker(void*) {
  for (;;) {
    Request req;
    if (xQueueReceive(g_queue, &req, pdMS_TO_TICKS(kHeartbeatMs)) != pdTRUE) {
      if (g_controller_ready.load()) publish_heartbeat();
      continue;
    }

    switch (req.op) {
      case Op::kCommissionQr:
      case Op::kCommissionPin:
      case Op::kCommissionCode:
        start_attempt(req);
        break;

      case Op::kCancel: {
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
        abort_pairing_locked();
        if (g_attempt_active.load()) {
          release_attempt(true);
          report(hubproto::MatterState::Failed, hubproto::MatterCode::Failed, 0);
        }
        break;
      }

      case Op::kCommand:
        handle_command(req);
        break;

      case Op::kIdentify:
        handle_identify(req);
        break;

      case Op::kUnpair:
        handle_unpair(req);
        break;

      case Op::kAttribute:
        handle_attribute(req);
        break;

      case Op::kDescriptorDone:
        handle_descriptor(true);
        break;

      case Op::kDescriptorFailed:
        handle_descriptor(false);
        break;

      case Op::kPowerSourceDone:
        handle_power_source();
        break;

      case Op::kCommissioned:
        handle_commissioned(req.node_id);
        break;

      case Op::kCommissionFailed: {
        const auto code = static_cast<hubproto::MatterCode>(req.code);
        if (g_attempt_active.load()) fail_attempt(code);
        break;
      }

      case Op::kPaseFailed: {
        // The attempt never got past the handshake. The slot is freed and the
        // app is told, so the next attempt is not blocked by a stale one and
        // the person is not left looking at a spinner.
        const auto code = static_cast<hubproto::MatterCode>(req.code);
        if (g_attempt_active.load()) {
          fail_attempt(code);
        } else {
          report(hubproto::MatterState::Failed, code, 0);
        }
        break;
      }

      case Op::kRestoreNext:
        if (!g_slots_loaded) {
          g_slots_loaded = true;
          load_slots();
        }
        start_next_restore();
        break;

      case Op::kRepublish: {
        // The hub has just cleared this chip's entities (a fresh declaration
        // cycle) and asked for them again. Every node we know must be declared
        // back — including the ones whose descriptor read failed this time
        // round: their last known entity list is declared instead, so the
        // device stays in the app instead of vanishing until it happens to
        // answer.
        for (auto& node : g_nodes) {
          if (!node.used) continue;
          // The list that works: the one just read, or the last one that did.
          const RuntimeEntity* ents = node.entity_count > 0 ? node.entities : node.known_entities;
          const std::uint8_t n = node.entity_count > 0 ? node.entity_count : node.known_entity_count;
          if (n == 0) continue;
          if (node.entity_count == 0) {
            ESP_LOGW(kTag,
                     "node 0x%016llx did not describe itself: re-declaring the %u entity(ies) "
                     "the hub already knows",
                     static_cast<unsigned long long>(node.node_id), static_cast<unsigned>(n));
          }
          for (std::uint8_t e = 0; e < n; ++e) publish_declare(ents[e]);
          // The node is read again: a fresh declaration cycle is the moment to
          // ask the device how it looks now.
          node.modelled = false;
        }
        publish_declare_end();
        // The nodes that did not answer are read again — but not in a tight
        // loop: the read that just failed is not repeated here, the next
        // declaration cycle is.
        Request next{Op::kRestoreNext};
        xQueueSend(g_queue, &next, 0);
        break;
      }

      case Op::kShareOpen:
        start_share(req);
        break;

      case Op::kShareResult:
        handle_share_result(req);
        break;
    }
  }
}

}  // namespace

void set_mirror(void* ctx, Mirror mirror) {
  g_mirror_ctx = ctx;
  g_mirror = mirror;
}

bool start(void* ctx, Sink sink, DatasetFn dataset, ProgressFn progress) {
  if (g_started) return true;
  g_ctx = ctx;
  g_sink = sink;
  g_dataset = dataset;
  g_progress = progress;

  g_queue = xQueueCreate(16, sizeof(Request));
  if (g_queue == nullptr) {
    ESP_LOGE(kTag, "no memory for the request queue");
    return false;
  }
  // The commissioning path is a deep CHIP call chain (PAKE, BLE, crypto) and overflowed
  // the console task's 8 KB; this task has the room and owns every CHIP call.
  if (xTaskCreate(worker, "matter_bridge", 12288 / sizeof(StackType_t), nullptr, 5, &g_task) !=
      pdPASS) {
    ESP_LOGE(kTag, "could not create the worker task");
    vQueueDelete(g_queue);
    g_queue = nullptr;
    return false;
  }
  // The opener is a singleton: register the callback once, right after the queue exists.
  esp_matter::controller::commissioning_window_opener::get_instance().set_callback(
      &on_share_manual_code);

  g_started = true;
  ESP_LOGI(kTag, "bridge up (worker task, %u slots)", static_cast<unsigned>(kSlots));
  return true;
}

void controller_ready() {
  g_controller_ready.store(true);
  ESP_LOGI(kTag, "commissioner ready");
}

bool ready() { return g_started && g_controller_ready.load(); }

bool attempt_running() { return g_attempt_active.load(); }

void restore() {
  if (!g_started) return;
  // The NVS table and the descriptors are the worker's business; this only asks it to start.
  Request req{Op::kRestoreNext};
  xQueueSend(g_queue, &req, 0);
}

void republish() {
  if (!g_started) return;
  Request req{Op::kRepublish};
  if (xQueueSend(g_queue, &req, 0) != pdTRUE) {
    ESP_LOGE(kTag, "the request queue is full: the Matter declarations are not repeated");
  }
}

Start commission_payload(std::uint8_t kind, const std::uint8_t* bytes, std::size_t len) {
  if (!ready()) return Start::kNotReady;
  if (kind != hubproto::kMatterKindQr) {
    // Service data and the enhanced advertisement identify a device but carry no setup
    // passcode: PASE cannot start without the QR code's one. The caller turns this into
    // the app's error — no attempt was started, so nothing is pushed to the app.
    return Start::kNoSetupHash;
  }
  const core::matter::Onboarding onboarding = core::matter::parse_onboarding(kind, bytes, len);
  if (!onboarding.valid) {
    ESP_LOGW(kTag, "commission_payload: bad QR payload (len=%u, version=%u, discriminator=%u, passcode=%u)",
             static_cast<unsigned>(len), static_cast<unsigned>(onboarding.version),
             static_cast<unsigned>(onboarding.discriminator), static_cast<unsigned>(onboarding.passcode));
    return Start::kBadPayload;
  }

  bool expected = false;
  if (!g_attempt_active.compare_exchange_strong(expected, true)) return Start::kBusy;

  Request req;
  req.op = Op::kCommissionQr;
  req.node_id = 0;
  req.len = static_cast<std::uint8_t>(len > sizeof(req.bytes) ? sizeof(req.bytes) : len);
  std::memcpy(req.bytes, bytes, req.len);
  if (xQueueSend(g_queue, &req, 0) != pdTRUE) {
    g_attempt_active.store(false);
    return Start::kBusy;
  }
  return Start::kStarted;
}

bool commission_pin(std::uint64_t node_id, std::uint32_t pincode, std::uint16_t discriminator,
                    bool with_dataset) {
  if (!ready() || node_id < 2 || pincode == 0 ||
      pincode > core::matter::kMaxSetupPasscode || discriminator > 0xFFF) {
    return false;
  }
  bool expected = false;
  if (!g_attempt_active.compare_exchange_strong(expected, true)) return false;

  Request req;
  req.op = Op::kCommissionPin;
  req.node_id = node_id;
  req.pincode = pincode;
  req.discriminator = discriminator;
  // The worker uses len != 0 as "this attempt needs a dataset" for the pin path.
  req.len = with_dataset ? 1 : 0;
  if (xQueueSend(g_queue, &req, 0) != pdTRUE) {
    g_attempt_active.store(false);
    return false;
  }
  return true;
}

bool commission_code(const char* code, bool with_dataset, std::uint64_t node_id) {
  if (!ready() || code == nullptr || node_id < 2) return false;
  const std::size_t len = std::strlen(code);
  if (len == 0 || len >= hubproto::kMatterMaxPayload) return false;
  bool expected = false;
  if (!g_attempt_active.compare_exchange_strong(expected, true)) return false;

  Request req;
  req.op = Op::kCommissionCode;
  req.node_id = node_id;
  req.len = static_cast<std::uint8_t>(len);
  std::memcpy(req.bytes, code, len);
  req.bytes[len] = '\0';
  // The worker uses a separate bit for "hand the Thread dataset over": the payload is
  // already in bytes[], so the flag cannot ride in len here.
  req.kind = with_dataset ? 1 : 0;
  if (xQueueSend(g_queue, &req, 0) != pdTRUE) {
    g_attempt_active.store(false);
    return false;
  }
  return true;
}

void cancel() {
  if (!g_started) return;
  Request req{Op::kCancel};
  xQueueSend(g_queue, &req, 0);
}

void set_share_handler(void* ctx, ShareFn fn) {
  g_share_ctx = ctx;
  g_share_fn = fn;
}

ShareResult share(std::uint16_t entity_id, std::uint16_t timeout_s) {
  if (!ready()) return ShareResult::kNotReady;
  if (g_attempt_active.load()) return ShareResult::kBusy;
  bool expected = false;
  if (!g_share_active.compare_exchange_strong(expected, true)) return ShareResult::kBusy;

  // Find the node that holds this entity. The entity table lives on the worker, but
  // the worker only reads/writes it from its own task and `share` runs on the caller's
  // (main loop / console task) — a stale read here just means kUnknownEntity, which is
  // what an entity that was dropped would look like anyway.
  RuntimeNode* node = nullptr;
  if (find_entity(entity_id, &node) == nullptr || node == nullptr) {
    g_share_active.store(false);
    return ShareResult::kUnknownEntity;
  }

  g_share_entity = entity_id;

  Request req;
  req.op = Op::kShareOpen;
  req.node_id = node->node_id;
  req.pincode = timeout_s;  // packed into the u32 slot
  if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
    g_share_active.store(false);
    g_share_entity = 0;
    return ShareResult::kNotReady;
  }
  return ShareResult::kStarted;
}

bool command(std::uint16_t seq, const std::uint8_t* payload, std::size_t len) {
  if (!g_started || payload == nullptr || len < 3 || len > sizeof(Request::bytes)) return false;
  Request req;
  req.op = Op::kCommand;
  req.seq = seq;
  req.len = static_cast<std::uint8_t>(len);
  std::memcpy(req.bytes, payload, len);
  return xQueueSend(g_queue, &req, 0) == pdTRUE;
}

bool identify(std::uint16_t entity_id, std::uint16_t seconds) {
  if (!g_started || seconds == 0 || seconds > 3600) return false;
  Request req;
  req.op = Op::kIdentify;
  req.entity = entity_id;
  req.seconds = seconds;
  if (xQueueSend(g_queue, &req, 0) != pdTRUE) {
    ESP_LOGE(kTag, "the request queue is full: the identify request is lost");
    return false;
  }
  return true;
}

RemoveResult unpair(std::uint16_t entity_id, std::uint16_t* entities, std::size_t capacity,
                    std::size_t& count) {
  count = 0;
  if (!ready()) return RemoveResult::kNotReady;
  if (g_attempt_active.load() || g_share_active.load()) return RemoveResult::kBusy;

  // The entity table lives on the worker task; this runs on the caller's. A stale read
  // here only means the device is already gone (kUnknownEntity) or that the list handed
  // back is a little out of date — the worker re-finds the node itself.
  RuntimeNode* node = nullptr;
  if (find_entity(entity_id, &node) == nullptr || node == nullptr) {
    return RemoveResult::kUnknownEntity;
  }
  for (std::uint8_t i = 0; i < node->entity_count && count < capacity; ++i) {
    entities[count++] = node->entities[i].id;
  }

  Request req;
  req.op = Op::kUnpair;
  req.entity = entity_id;
  if (xQueueSend(g_queue, &req, pdMS_TO_TICKS(50)) != pdTRUE) {
    count = 0;
    return RemoveResult::kNotReady;
  }
  return RemoveResult::kQueued;
}

bool can_identify(std::uint16_t entity_id) {
  for (auto& node : g_nodes) {
    if (!node.used) continue;
    for (std::uint8_t i = 0; i < node.entity_count; ++i) {
      if (node.entities[i].id == entity_id) return node.has_identify;
    }
  }
  return false;
}

// A chip-meta COMMAND from the brain (the console's `unpair`/`identify` and the
// app's "Remove device" reach us this way — see send_chip_meta() in the brain).
//
// The commissioner is the Matter side of the hub: it holds the node in its
// fabric, so it is the one that can take a device out of it. Only the
// commissioner image runs it — the server image (the Thread border router) has
// no CHIP controller, so it must say so rather than swallow the request: the
// person pressed "Remove device" and nothing happened.
bool meta(std::uint8_t attr, std::uint16_t arg) {
  switch (attr) {
    case hubproto::kChipMetaUnpair: {
      std::uint16_t ids[8] = {};
      std::size_t count = 0;
      const RemoveResult r = unpair(arg, ids, sizeof(ids) / sizeof(ids[0]), count);
      switch (r) {
        case RemoveResult::kQueued:
          ESP_LOGI(kTag, "meta: unpair entity 0x%04x — the worker takes it out of the fabric",
                   static_cast<unsigned>(arg));
          break;
        case RemoveResult::kNotReady:
          ESP_LOGW(kTag, "meta: unpair entity 0x%04x — the commissioner is not up yet",
                   static_cast<unsigned>(arg));
          break;
        case RemoveResult::kBusy:
          ESP_LOGW(kTag, "meta: unpair entity 0x%04x — the commissioner is busy",
                   static_cast<unsigned>(arg));
          break;
        case RemoveResult::kUnknownEntity:
          ESP_LOGW(kTag, "meta: unpair entity 0x%04x — no such Matter device",
                   static_cast<unsigned>(arg));
          break;
      }
      return r == RemoveResult::kQueued;
    }
    case hubproto::kChipMetaIdentify: {
      const bool ok = identify(arg, 10);
      ESP_LOGI(kTag, "meta: identify entity 0x%04x — %s", static_cast<unsigned>(arg),
               ok ? "sent" : "not sent");
      return ok;
    }
    case hubproto::kChipMetaPair:
      // Pairing is the Zigbee coordinator's business; the Matter side pairs
      // through the phone (the QR code), not through the network.
      ESP_LOGW(kTag, "meta: pair is not a Matter operation");
      return false;
    default:
      ESP_LOGW(kTag, "meta: unknown op %u", static_cast<unsigned>(attr));
      return false;
  }
}

}  // namespace commissioner
