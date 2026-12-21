// The server image's live values for the Matter devices this hub commissioned.
//
// See matter_subscription.hpp for the why. The short version: the
// commissioner image subscribes to a device while it is commissioning it, and
// then swaps back to this image — taking the subscription with it. The device
// stays in the app, but its readings stop. This module subscribes again, this
// time by the operational address the commissioner saved in NVS, and turns the
// reports into STATE frames.
//
// Two rules the code below follows, both learned the hard way:
//
//   1. One task owns every CHIP call and every publish into the bus. The
//      attribute reports arrive on CHIP's own task; publishing from there
//      would touch the bus under the CHIP stack lock, and the bus publish
//      takes a mutex — the two would deadlock. So the reports go through a
//      queue and are published from this module's task.
//
//   2. The address is a *fallback*, not a replacement. CHIP still tries
//      DNS-SD first: the server image is the Border Router, and a device that
//      is reachable over the LAN must be found there. Only when the lookup
//      does not answer does CHIP take the address from NVS — a Thread device
//      that registers in ".default.service.arpa." is invisible to a resolver
//      that only speaks "local".

#include "matter_subscription.hpp"

#include "commissioner.hpp"  // kChipId, kBootId — the same identity in both images
#include "core/bus.hpp"
#include "core/matter_entity.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"
#include "hubproto/version.hpp"

#include <esp_log.h>
#include <esp_openthread.h>
#include <esp_openthread_lock.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <openthread/srp_server.h>

#include <app/CASESessionManager.h>
#include <app/server/Server.h>
#include <credentials/CHIPCert.h>
#include <credentials/FabricTable.h>
#include <credentials/GroupDataProvider.h>
#include <crypto/CHIPCryptoPAL.h>
#include <esp_matter.h>
#include <esp_matter_controller_cluster_command.h>
#include <esp_matter_controller_subscribe_command.h>
#include <esp_matter_controller_utils.h>
#include <inet/IPAddress.h>
#include <lib/asn1/ASN1.h>
#include <lib/core/TLVReader.h>
#include <lib/support/CHIPMem.h>
#include <lib/support/PersistentStorageMacros.h>
#include <lib/support/ScopedMemoryBuffer.h>
#include <lib/support/TestGroupData.h>
#include <transport/raw/PeerAddress.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace matter_subscription {

namespace {

constexpr const char* kTag = "matter_subscr";

constexpr std::size_t kMaxNodes = 4;
constexpr std::size_t kMaxEntities = 4;
constexpr std::size_t kMaxAttrs = 8;

// How long CHIP waits for the DNS-SD lookup before it takes the address from
// NVS. Upstream's default is 5 s; it is spelled out here so the behaviour is
// visible in the log and does not change under us.
constexpr std::uint16_t kFallbackTimeoutSeconds = 5;

// The subscription's intervals, in seconds. A sleepy sensor reports rarely
// (its own max-interval is minutes), so a short min-interval buys nothing and
// costs battery on both sides; a long max-interval means the hub's copy of a
// reading can be minutes old. These are the commissioner's own numbers.
constexpr std::uint16_t kMinInterval = 1;
constexpr std::uint16_t kMaxInterval = 60;

// How often the subscription is tried again while it has not come up.
//
// A sleepy Matter sensor answers a DNS-SD query minutes later, so the attempt
// made at boot finds nothing: the device was still asleep. The retry is what
// turns "the values are null forever" into "the values arrive when the device
// next wakes up". 30 s is a compromise — a device that is awake answers at
// once, and a sleeping one is polled about twice a minute, which is less
// than the device's own poll cycle but frequent enough to feel immediate.
constexpr TickType_t kRetryIntervalMs = 30000;

// How long the task waits when there is nothing to retry. It does not die: a
// subscription can end later (the device rebooted, the mesh changed), and the
// task has to be there to bring it back.
constexpr TickType_t kRetryIdleMs = 60000;

// Safety valve for g_in_flight: CASE establishment times out around 35 s, so if
// neither on_established nor on_connect_failure fired after 90 s, allow a retry.
constexpr TickType_t kInFlightTimeoutMs = 90000;

// If a node is marked subscribed but delivers no attribute reports for 10 min
// (far beyond kMaxInterval = 60 s), force a re-subscribe using the latest
// SRP/NVS address.
constexpr TickType_t kStaleReportMs = 10 * 60 * 1000;

// The queue between CHIP's callbacks and this module's task. A report is a
// few bytes, and a full queue means a slow worker, not a lost subscription:
// the next report brings the same value again.
constexpr std::size_t kQueueLength = 16;

// What a report carries. The TLV reader is gone by the time the worker gets
// to it, so the value is decoded right away — in the callback, on CHIP's task,
// where the reader is still alive.
struct Report {
  std::uint64_t node_id = 0;
  std::uint16_t endpoint = 0;
  std::uint32_t cluster = 0;
  std::uint32_t path = 0;
  // The value, in the shape the TLV layer handed it over.
  std::uint8_t kind = 0;  // 1 = bool, 2 = signed, 3 = unsigned
  bool boolean = false;
  std::int64_t signed_value = 0;
  std::uint64_t unsigned_value = 0;
};

struct IdentifyReq {
  std::uint64_t node_id = 0;
  std::uint16_t endpoint = 1;
  std::uint16_t seconds = 10;
};

QueueHandle_t g_queue = nullptr;
QueueHandle_t g_identify_q = nullptr;
SemaphoreHandle_t g_mu = nullptr;
core::Bus* g_bus = nullptr;
bool g_started = false;

// The nodes this module subscribes to. A copy, not a pointer: the caller
// (matter_subscriber.cpp) owns its own table and this one outlives the call.
// Guarded by g_mu (read by worker_task/retry_task, mutated by remove_node).
Node g_nodes[kMaxNodes];
std::size_t g_node_count = 0;

// Has the subscription to this node come up? A Matter sensor is sleepy: it
// answers a DNS-SD query minutes later, so the first attempt usually finds
// nothing and has to be repeated. The flag is set when a subscription is
// established (subscribe_command's callback) and cleared when the attempt
// fails.
std::atomic<bool> g_subscribed[kMaxNodes];
// True while a subscribe_command attempt is in flight for this slot, so
// retry_task does not stack overlapping attempts (CASE timeout is ~35 s while
// retry_task wakes every 30 s).
std::atomic<bool> g_in_flight[kMaxNodes];
std::atomic<TickType_t> g_in_flight_since[kMaxNodes];
std::atomic<TickType_t> g_last_report_tick[kMaxNodes];

// ---- publishing into the hub bus ---------------------------------------------------------

hubproto::Header header(hubproto::MsgType type, std::uint16_t entity) {
  hubproto::Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = type;
  // The Matter pseudo-chip: the same identity the commissioner used, and the
  // same one matter_subscriber.cpp announces the entities under. The boot id
  // is fixed (not the chip's), because the core uses a change of it as its
  // resync primitive — a frame whose boot_id differs from the chip's
  // registered one clears that chip's entities. The server image and the
  // commissioner image must therefore announce the same boot id, or the
  // entities vanish the moment the image changes.
  h.chip_id = commissioner::kChipId;
  h.boot_id = commissioner::kBootId;
  h.entity_id = entity;
  return h;
}

void publish_state(std::uint16_t entity, std::uint8_t attr, const hubproto::Value& value) {
  if (g_bus == nullptr) return;
  const hubproto::StateEntry entry{attr, value};
  std::uint8_t buf[2 + 1 + 1 + 4] = {};
  const auto enc = hubproto::encode_state(entity, &entry, 1, buf, sizeof(buf));
  if (!enc.ok) return;
  g_bus->publish(header(hubproto::MsgType::State, entity), buf, enc.len);
}

// ---- matching a report to an entity ---------------------------------------------------------
//
// A report says "node X, endpoint E, cluster C, attribute P" and nothing
// else. The hub's entity is a merge of several Matter endpoints (a
// temperature sensor and a humidity sensor of one device are one card in the
// app), so the path is what says which attribute of which entity the reading
// belongs to.
//
// The matching itself is core::matter::match_report — the same function the
// host tests cover. It takes the node's entities with their hub ids, which is
// exactly the shape this module keeps them in.

// ---- the subscription state ------------------------------------------------------------------
//
// A Matter sensor is sleepy: it answers a DNS-SD query minutes later, so the
// first attempt usually finds nothing. The subscription has to be retried
// until the device answers — and if it once came up, the retry stops (the
// subscription is then kept alive by CHIP itself).

// The index of a node in g_nodes, or -1. Caller holds g_mu (or calls from a
// callback where only the slot index is needed for atomic flags).
int index_of_locked(std::uint64_t node_id) {
  for (std::size_t i = 0; i < g_node_count; ++i) {
    if (g_nodes[i].node_id == node_id) return static_cast<int>(i);
  }
  return -1;
}

int index_of(std::uint64_t node_id) {
  if (g_mu == nullptr) return index_of_locked(node_id);
  xSemaphoreTake(g_mu, portMAX_DELAY);
  const int idx = index_of_locked(node_id);
  xSemaphoreGive(g_mu);
  return idx;
}

void mark_subscribed(std::uint64_t node_id) {
  const int index = index_of(node_id);
  if (index < 0) return;
  g_subscribed[index].store(true);
  g_in_flight[index].store(false);
  g_in_flight_since[index].store(0);
  g_last_report_tick[index].store(xTaskGetTickCount());
}

void mark_unsubscribed(std::uint64_t node_id) {
  const int index = index_of(node_id);
  if (index < 0) return;
  g_subscribed[index].store(false);
  g_in_flight[index].store(false);
  g_in_flight_since[index].store(0);
}

// ---- the CHIP callback ------------------------------------------------------------------------

// The report arrives on CHIP's own task. It is decoded here — the TLV reader
// dies with the callback — and handed to the worker through the queue.
void on_attribute_report(std::uint64_t node_id, const chip::app::ConcreteDataAttributePath& path,
                         chip::TLV::TLVReader* data, const chip::app::StatusIB& status) {
  if (data == nullptr || status.ToChipError() != CHIP_NO_ERROR) return;

  Report report;
  report.node_id = node_id;
  report.endpoint = path.mEndpointId;
  report.cluster = path.mClusterId;
  report.path = path.mAttributeId;

  const chip::TLV::TLVType type = data->GetType();
  if (type == chip::TLV::kTLVType_Boolean) {
    report.kind = 1;
    if (data->Get(report.boolean) != CHIP_NO_ERROR) return;
  } else if (type == chip::TLV::kTLVType_SignedInteger) {
    report.kind = 2;
    if (data->Get(report.signed_value) != CHIP_NO_ERROR) return;
  } else if (type == chip::TLV::kTLVType_UnsignedInteger) {
    report.kind = 3;
    if (data->Get(report.unsigned_value) != CHIP_NO_ERROR) return;
  } else {
    // A string, a list, an enum8 that came as something else: nothing the
    // hub models.
    return;
  }

  if (xQueueSend(g_queue, &report, 0) != pdTRUE) {
    ESP_LOGW(kTag, "attribute report dropped: the request queue is full");
  }
  const int idx = index_of(node_id);
  if (idx >= 0) {
    g_last_report_tick[idx].store(xTaskGetTickCount());
  }
}

// ---- controller fabric in the server image ----------------------------------------------------
//
// Devices commissioned by this hub belong to the commissioner's fabric
// (FabricId = 1, NodeId = 112233 — see commissioner_mode.cpp), NOT to any
// external admin fabric (Apple Home, Home Assistant, ...) that the Matter
// Bridge accessory joined.
//
// In esp-matter, setup_commissioner() adds that fabric with an ephemeral
// operational keypair (AddNewPendingFabricWithProvidedOpKey), so its private
// key is not persisted in OperationalKeystore; after rebooting into the server
// image, chip::Server's FabricTable only has the external admin fabrics.
//
// The commissioner's Root CA / ICA cert and ICA keypair *are* persisted in the
// shared chip-kvs NVS by ExampleOperationalCredentialsIssuer. So we load them
// here, issue a fresh operational NOC for (kControllerFabricId, kControllerNodeId),
// install it into Server::GetFabricTable() with AdvertiseIdentity::No (so the
// bridge does not advertise an extra mDNS identity), and configure its default
// IPK so CASE Sigma1/Sigma2 matches the commissioned devices.
constexpr chip::NodeId kControllerNodeId = 112233;
constexpr chip::FabricId kControllerFabricId = 1;
constexpr std::uint16_t kControllerVendorId = 0xFFF1;
std::atomic<chip::FabricIndex> g_controller_fabric{chip::kUndefinedFabricIndex};

chip::FabricIndex init_controller_fabric_impl() {

  esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
  auto& server = chip::Server::GetInstance();
  chip::FabricTable& table = server.GetFabricTable();
  chip::PersistentStorageDelegate& storage = server.GetPersistentStorage();

  // Read the commissioner's persisted RCAC, ICAC (DER X.509) and ICA keypair.
  chip::Platform::ScopedMemoryBuffer<std::uint8_t> rcac_der;
  chip::Platform::ScopedMemoryBuffer<std::uint8_t> icac_der;
  chip::Platform::ScopedMemoryBuffer<std::uint8_t> noc_der;
  chip::Platform::ScopedMemoryBuffer<std::uint8_t> rcac_tlv;
  chip::Platform::ScopedMemoryBuffer<std::uint8_t> icac_tlv;
  chip::Platform::ScopedMemoryBuffer<std::uint8_t> noc_tlv;
  if (!rcac_der.Alloc(chip::Credentials::kMaxDERCertLength) ||
      !icac_der.Alloc(chip::Credentials::kMaxDERCertLength) ||
      !noc_der.Alloc(chip::Credentials::kMaxDERCertLength) ||
      !rcac_tlv.Alloc(chip::Credentials::kMaxCHIPCertLength) ||
      !icac_tlv.Alloc(chip::Credentials::kMaxCHIPCertLength) ||
      !noc_tlv.Alloc(chip::Credentials::kMaxCHIPCertLength)) {
    ESP_LOGE(kTag, "controller fabric: out of memory for cert buffers");
    return chip::kUndefinedFabricIndex;
  }

  constexpr char kRcacKey[] = "ExampleCARootCert";
  constexpr char kIcacKey[] = "ExampleCAIntermediateCert";
  constexpr char kIcaKeypairKey[] = "ExampleOpCredsICAKey";

  std::uint16_t rcac_der_len = chip::Credentials::kMaxDERCertLength;
  std::uint16_t icac_der_len = chip::Credentials::kMaxDERCertLength;
  CHIP_ERROR err = CHIP_NO_ERROR;
  PERSISTENT_KEY_OP(static_cast<std::uint64_t>(0), kRcacKey, key,
                    err = storage.SyncGetKeyValue(key, rcac_der.Get(), rcac_der_len));
  if (err != CHIP_NO_ERROR) {
    ESP_LOGW(kTag, "controller fabric: no persisted RCAC in NVS (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }
  PERSISTENT_KEY_OP(static_cast<std::uint64_t>(0), kIcacKey, key,
                    err = storage.SyncGetKeyValue(key, icac_der.Get(), icac_der_len));
  if (err != CHIP_NO_ERROR) {
    ESP_LOGW(kTag, "controller fabric: no persisted ICAC in NVS (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::Crypto::P256SerializedKeypair serialized_ica;
  std::uint16_t ica_key_len = static_cast<std::uint16_t>(serialized_ica.Capacity());
  PERSISTENT_KEY_OP(static_cast<std::uint64_t>(0), kIcaKeypairKey, key,
                    err = storage.SyncGetKeyValue(key, serialized_ica.Bytes(), ica_key_len));
  if (err != CHIP_NO_ERROR || serialized_ica.SetLength(ica_key_len) != CHIP_NO_ERROR) {
    ESP_LOGW(kTag, "controller fabric: no persisted ICA key in NVS (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::Crypto::P256Keypair ica_key;
  err = ica_key.Deserialize(serialized_ica);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: cannot deserialize ICA key (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::Crypto::P256Keypair op_key;
  err = op_key.Initialize(chip::Crypto::ECPKeyTarget::ECDSA);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: cannot generate operational key (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::Credentials::ChipDN icac_dn;
  const chip::ByteSpan rcac_der_span(rcac_der.Get(), rcac_der_len);
  const chip::ByteSpan icac_der_span(icac_der.Get(), icac_der_len);
  err = chip::Credentials::ExtractSubjectDNFromX509Cert(icac_der_span, icac_dn);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: bad ICAC DN (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::Credentials::ChipDN noc_dn;
  err = noc_dn.AddAttribute_MatterFabricId(kControllerFabricId);
  if (err == CHIP_NO_ERROR) err = noc_dn.AddAttribute_MatterNodeId(kControllerNodeId);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: cannot build NOC DN (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::ASN1::ASN1UniversalTime effective{};
  effective.Year = 2021;
  effective.Month = 1;
  effective.Day = 1;
  std::uint32_t now_epoch = 0;
  constexpr std::uint32_t kValiditySec = 365u * 24u * 60u * 60u * 10u;
  err = chip::Credentials::ASN1ToChipEpochTime(effective, now_epoch);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: epoch time failed (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::MutableByteSpan noc_der_span(noc_der.Get(), chip::Credentials::kMaxDERCertLength);
  chip::Credentials::X509CertRequestParams noc_req = {
      /*SerialNumber=*/1, now_epoch, now_epoch + kValiditySec, noc_dn, icac_dn};
  err = chip::Credentials::NewNodeOperationalX509Cert(noc_req, op_key.Pubkey(), ica_key,
                                                      noc_der_span);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: cannot sign NOC (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::MutableByteSpan rcac_tlv_span(rcac_tlv.Get(), chip::Credentials::kMaxCHIPCertLength);
  chip::MutableByteSpan icac_tlv_span(icac_tlv.Get(), chip::Credentials::kMaxCHIPCertLength);
  chip::MutableByteSpan noc_tlv_span(noc_tlv.Get(), chip::Credentials::kMaxCHIPCertLength);
  if ((err = chip::Credentials::ConvertX509CertToChipCert(rcac_der_span, rcac_tlv_span)) !=
          CHIP_NO_ERROR ||
      (err = chip::Credentials::ConvertX509CertToChipCert(icac_der_span, icac_tlv_span)) !=
          CHIP_NO_ERROR ||
      (err = chip::Credentials::ConvertX509CertToChipCert(noc_der_span, noc_tlv_span)) !=
          CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: X509->CHIP cert conversion failed (%s)",
             chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  chip::Credentials::P256PublicKeySpan root_pub_span;
  err = chip::Credentials::ExtractPublicKeyFromChipCert(rcac_tlv_span, root_pub_span);
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "controller fabric: cannot extract root pubkey (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }
  chip::Crypto::P256PublicKey root_pub(root_pub_span);

  const chip::FabricInfo* existing = table.FindFabric(root_pub, kControllerFabricId);
  chip::FabricIndex fabric_index = chip::kUndefinedFabricIndex;
  if (existing != nullptr) {
    fabric_index = existing->GetFabricIndex();
    err = table.UpdatePendingFabricWithProvidedOpKey(
        fabric_index, noc_tlv_span, icac_tlv_span, &op_key,
        /*isExistingOpKeyExternallyOwned=*/false,
        chip::FabricTable::AdvertiseIdentity::No);
  } else {
    err = table.AddNewPendingTrustedRootCert(rcac_tlv_span);
    if (err == CHIP_NO_ERROR) {
      err = table.AddNewPendingFabricWithProvidedOpKey(
          noc_tlv_span, icac_tlv_span, kControllerVendorId, &op_key,
          /*isExistingOpKeyExternallyOwned=*/false, &fabric_index,
          chip::FabricTable::AdvertiseIdentity::No);
    }
  }
  if (err == CHIP_NO_ERROR) {
    err = table.CommitPendingFabricData();
  } else {
    table.RevertPendingFabricData();
  }
  if (err != CHIP_NO_ERROR || fabric_index == chip::kUndefinedFabricIndex) {
    ESP_LOGE(kTag, "controller fabric: cannot install into FabricTable (%s)", chip::ErrorStr(err));
    return chip::kUndefinedFabricIndex;
  }

  // Install the commissioner's default IPK for this fabric so CASE DestinationID
  // matches what the commissioned devices hold.
  const chip::FabricInfo* info = table.FindFabricWithIndex(fabric_index);
  if (info != nullptr) {
    std::uint8_t cfid_bytes[sizeof(std::uint64_t)] = {};
    chip::MutableByteSpan cfid_span(cfid_bytes);
    if (info->GetCompressedFabricIdBytes(cfid_span) == CHIP_NO_ERROR) {
      auto* gdp = chip::Credentials::GetGroupDataProvider();
      if (gdp != nullptr) {
        const CHIP_ERROR ipk_err = chip::Credentials::SetSingleIpkEpochKey(
            gdp, fabric_index, chip::GroupTesting::DefaultIpkValue::GetDefaultIpk(), cfid_span);
        if (ipk_err != CHIP_NO_ERROR) {
          ESP_LOGW(kTag, "controller fabric: SetSingleIpkEpochKey failed (%s)",
                   chip::ErrorStr(ipk_err));
        }
      }
    }
    ESP_LOGI(kTag, "controller fabric ready: index=%u compressed=0x%016llx fabric=%llu node=%llu",
             static_cast<unsigned>(fabric_index),
             static_cast<unsigned long long>(info->GetCompressedFabricId()),
             static_cast<unsigned long long>(info->GetFabricId()),
             static_cast<unsigned long long>(info->GetNodeId()));
  }

  g_controller_fabric.store(fabric_index);
  return fabric_index;
}

// Run init_controller_fabric_impl() on a temporary task with an 8 KB stack
// (ECDSA signing + X.509/CHIP cert conversion + FabricTable commit exceed the
// 3 KB stack of retry_task / main_task), then free the stack immediately.
chip::FabricIndex ensure_controller_fabric() {
  const chip::FabricIndex cached = g_controller_fabric.load();
  if (cached != chip::kUndefinedFabricIndex) return cached;

  struct Ctx {
    SemaphoreHandle_t done = nullptr;
    chip::FabricIndex result = chip::kUndefinedFabricIndex;
  };
  Ctx ctx;
  ctx.done = xSemaphoreCreateBinary();
  if (ctx.done == nullptr) return chip::kUndefinedFabricIndex;

  auto runner = [](void* arg) {
    auto* c = static_cast<Ctx*>(arg);
    c->result = init_controller_fabric_impl();
    xSemaphoreGive(c->done);
    vTaskDelete(nullptr);
  };
  if (xTaskCreate(runner, "matter_fab", 8192, &ctx, 4, nullptr) != pdPASS) {
    vSemaphoreDelete(ctx.done);
    ESP_LOGE(kTag, "controller fabric: cannot spawn init task");
    return chip::kUndefinedFabricIndex;
  }
  xSemaphoreTake(ctx.done, portMAX_DELAY);
  vSemaphoreDelete(ctx.done);
  return ctx.result;
}

// ---- opening the session ----------------------------------------------------------------------

// Look up a node's current operational IPv6 + port in the Thread SRP server
// running on this same chip. A Thread device registers its Matter operational
// service as "<16-hex-compressed-fabric>-<16-hex-node-id>._matter._tcp.<domain>".
// When a device re-attaches with a new IPv6 address, SRP has the live one while
// NVS still holds the address from commissioning time.
bool lookup_srp(std::uint64_t node_id, std::uint8_t out_ipv6[16], std::uint16_t& out_port) {
  otInstance* ot = esp_openthread_get_instance();
  if (ot == nullptr) return false;

  char suffix[18];
  std::snprintf(suffix, sizeof(suffix), "-%016llX", static_cast<unsigned long long>(node_id));

  bool found = false;
  esp_openthread_lock_acquire(portMAX_DELAY);
  const otSrpServerHost* host = nullptr;
  while (!found && (host = otSrpServerGetNextHost(ot, host)) != nullptr) {
    if (otSrpServerHostIsDeleted(host)) continue;
    const otSrpServerService* service = nullptr;
    while ((service = otSrpServerHostGetNextService(host, service)) != nullptr) {
      if (otSrpServerServiceIsDeleted(service)) continue;
      const char* inst = otSrpServerServiceGetInstanceName(service);
      if (inst == nullptr) continue;
      // Case-insensitive search for "-<16-hex-node-id>" in the instance name.
      const std::size_t slen = std::strlen(suffix);
      bool match = false;
      for (const char* p = inst; *p != '\0'; ++p) {
        std::size_t k = 0;
        while (k < slen && p[k] != '\0') {
          char a = p[k];
          if (a >= 'a' && a <= 'f') a = static_cast<char>(a - 'a' + 'A');
          if (a != suffix[k]) break;
          ++k;
        }
        if (k == slen) { match = true; break; }
      }
      if (!match) continue;

      std::uint8_t addr_count = 0;
      const otIp6Address* addrs = otSrpServerHostGetAddresses(host, &addr_count);
      if (addrs == nullptr || addr_count == 0) continue;
      // Prefer a non-link-local address (mesh-local / OMR).
      const otIp6Address* picked = &addrs[0];
      for (std::uint8_t a = 0; a < addr_count; ++a) {
        const auto& b = addrs[a].mFields.m8;
        if (!(b[0] == 0xfe && (b[1] & 0xc0) == 0x80)) {
          picked = &addrs[a];
          break;
        }
      }
      std::memcpy(out_ipv6, picked->mFields.m8, 16);
      out_port = otSrpServerServiceGetPort(service);
      found = true;
      break;
    }
  }
  esp_openthread_lock_release();
  return found;
}

// The address from NVS (or SRP), as a resolve result CHIP can use.
//
// The bytes are the raw IPv6 in network order. CHIP's IPAddress is built
// from a string here rather than from the bytes: the byte-wise constructor
// depends on the platform (lwIP's ip6_addr_t or OpenThread's otIp6Address),
// and the string is the one form that is the same everywhere.
bool build_fallback_addr(std::uint64_t node_id, const std::uint8_t ipv6[16],
                         std::uint16_t port, chip::AddressResolve::ResolveResult& out) {
  // "xxxx:xxxx:xxxx:xxxx:xxxx:xxxx:xxxx:xxxx" — eight groups of two bytes.
  char text[40];
  std::snprintf(text, sizeof(text), "%02x%02x:%02x%02x:%02x%02x:%02x%02x:"
                                 "%02x%02x:%02x%02x:%02x%02x:%02x%02x",
                ipv6[0], ipv6[1], ipv6[2], ipv6[3], ipv6[4], ipv6[5], ipv6[6], ipv6[7],
                ipv6[8], ipv6[9], ipv6[10], ipv6[11], ipv6[12], ipv6[13], ipv6[14], ipv6[15]);
  chip::Inet::IPAddress ip;
  if (!chip::Inet::IPAddress::FromString(text, ip)) {
    ESP_LOGE(kTag, "the saved address of node 0x%016llx is not an address: %s",
             static_cast<unsigned long long>(node_id), text);
    return false;
  }
  out = chip::AddressResolve::ResolveResult{};
  out.address = chip::Transport::PeerAddress::UDP(ip, port);
  return true;
}

// Subscribe to one node. Returns true if the command was submitted to CHIP.
bool subscribe_node(const Node& node) {
  using chip::app::AttributePathParams;
  using chip::app::EventPathParams;
  using chip::Platform::ScopedMemoryBufferWithSize;

  std::size_t count = 0;
  for (std::uint8_t e = 0; e < node.entity_count; ++e) count += node.entities[e].attr_count;
  if (count == 0) {
    ESP_LOGW(kTag, "node 0x%016llx has no attributes to subscribe to",
             static_cast<unsigned long long>(node.node_id));
    return false;
  }

  ScopedMemoryBufferWithSize<AttributePathParams> paths;
  ScopedMemoryBufferWithSize<EventPathParams> events;
  paths.Alloc(count);
  if (paths.Get() == nullptr) {
    ESP_LOGE(kTag, "no memory for the subscription paths");
    return false;
  }
  std::size_t n = 0;
  for (std::uint8_t e = 0; e < node.entity_count; ++e) {
    for (std::uint8_t a = 0; a < node.entities[e].attr_count; ++a) {
      const core::matter::NodeAttr& attr = node.entities[e].attrs[a];
      paths[n++] = AttributePathParams(attr.endpoint, attr.cluster, attr.path);
    }
  }

  auto on_terminated = [](std::uint64_t remote_node, std::uint32_t subscription_id) {
    ESP_LOGW(kTag, "subscription 0x%08x to node 0x%016llx ended", subscription_id,
             static_cast<unsigned long long>(remote_node));
    mark_unsubscribed(remote_node);
  };
  auto on_connect_failure = [](void*, const chip::ScopedNodeId& peer, CHIP_ERROR error) {
    ESP_LOGW(kTag, "cannot subscribe to Matter node 0x%016llx: %s",
             static_cast<unsigned long long>(peer.GetNodeId()), chip::ErrorStr(error));
    mark_unsubscribed(peer.GetNodeId());
  };
  // The subscription is up: the device was found and it now reports to us.
  auto on_established = [](std::uint64_t remote_node, std::uint32_t subscription_id) {
    ESP_LOGI(kTag, "subscription 0x%08x to node 0x%016llx is established", subscription_id,
             static_cast<unsigned long long>(remote_node));
    mark_subscribed(remote_node);
  };

  auto* cmd = chip::Platform::New<esp_matter::controller::subscribe_command>(
      node.node_id, std::move(paths), std::move(events), /*min_interval=*/kMinInterval,
      /*max_interval=*/kMaxInterval, /*auto_resubscribe=*/true, on_attribute_report, nullptr,
      +on_established, +on_terminated, +on_connect_failure, /*keep_subscription=*/true);
  if (cmd == nullptr) {
    ESP_LOGE(kTag, "no memory for the subscription command");
    return false;
  }
  const esp_err_t err = [&] {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    return cmd->send_command();
  }();
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "cannot subscribe: %s", esp_err_to_name(err));
    mark_unsubscribed(node.node_id);
    return false;
  }
  return true;
}

// Open a CASE session to the node and subscribe, with the live SRP address (or
// the saved NVS address) as the fallback for the address lookup.
void open_and_subscribe(std::size_t slot_index, const Node& node) {
  // Prefer a fresh address from the local Thread SRP server if the device is
  // registered there; otherwise fall back to the NVS address from commissioning.
  std::uint8_t fb_ipv6[16] = {};
  std::uint16_t fb_port = 0;
  bool fb_used = false;
  if (lookup_srp(node.node_id, fb_ipv6, fb_port)) {
    fb_used = true;
    ESP_LOGI(kTag, "node 0x%016llx: using live SRP address (port %u)",
             static_cast<unsigned long long>(node.node_id), static_cast<unsigned>(fb_port));
  } else if (node.addr_used) {
    std::memcpy(fb_ipv6, node.addr_ipv6, 16);
    fb_port = node.addr_port;
    fb_used = true;
  }

  chip::AddressResolve::ResolveResult fallback;
  const bool have_fallback = fb_used && build_fallback_addr(node.node_id, fb_ipv6, fb_port, fallback);

  if (!have_fallback) {
    // No address: the node can only be found through DNS-SD. That works for a
    // device on the LAN, but not for a Thread device (the server image's
    // resolver answers in "local"). Try anyway — the attempt costs nothing and
    // a device that is reachable does come back.
    ESP_LOGW(kTag,
             "node 0x%016llx has no saved address: trying DNS-SD only",
             static_cast<unsigned long long>(node.node_id));
  } else {
    ESP_LOGI(kTag, "node 0x%016llx: the fallback address is ready (port %u)",
             static_cast<unsigned long long>(node.node_id),
             static_cast<unsigned>(fb_port));
  }

  // Use the hub's own controller fabric (FabricId = 1, NodeId = 112233) — NOT
  // the first fabric in Server::GetFabricTable(), which belongs to an external
  // admin (Apple Home / Home Assistant) that the commissioned sensor does not
  // trust (NoSharedTrustRoots / CHIP:0xC9).
  const chip::FabricIndex fabric = ensure_controller_fabric();
  if (fabric == chip::kUndefinedFabricIndex) {
    ESP_LOGW(kTag, "controller fabric unavailable: cannot reach node 0x%016llx",
             static_cast<unsigned long long>(node.node_id));
    return;
  }
  // Tell the controller's command layer which fabric to use.
  esp_matter::controller::set_fabric_index(fabric);
  ESP_LOGI(kTag, "the Matter fabric index is %u", static_cast<unsigned>(fabric));

  const chip::ScopedNodeId peer(node.node_id, fabric);

  // The session is opened first, and the fallback address is handed over with
  // it: CHIP's FindOrEstablishSession takes the fallback as an argument and
  // charges it to the session *before* the DNS-SD lookup starts. That is the
  // whole trick — the lookup runs, fails to find the Thread device, and the
  // timer falls back to the address from NVS.
  //
  // The subscribe_command opens a session of its own, but it asks for one
  // *without* a fallback — and CHIP reuses the session that already exists,
  // which is the one with the fallback in it. That is why the session is
  // opened here first, with the fallback, and the command goes second.
  //
  // No connection callback is passed: the command asks for the session itself
  // right after, and the session that exists by then is the one wanted.
  chip::Optional<chip::AddressResolve::ResolveResult> fallback_opt =
      have_fallback ? chip::Optional<chip::AddressResolve::ResolveResult>(fallback)
                    : chip::NullOptional;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    auto* mgr = chip::Server::GetInstance().GetCASESessionManager();
#if CHIP_DEVICE_CONFIG_ENABLE_AUTOMATIC_CASE_RETRIES
    // The overload that takes the fallback has the retry parameters in front
    // of it when the automatic retries are compiled in.
    mgr->FindOrEstablishSession(peer, nullptr, nullptr, /*attemptCount=*/1, /*onRetry=*/nullptr,
                                 chip::TransportPayloadCapability::kMRPPayload, fallback_opt);
#else
    mgr->FindOrEstablishSession(peer, nullptr, nullptr,
                                 chip::TransportPayloadCapability::kMRPPayload, fallback_opt);
#endif
  }
  ESP_LOGI(kTag, "node 0x%016llx: the session is on its way",
           static_cast<unsigned long long>(node.node_id));

  if (slot_index < kMaxNodes) {
    g_in_flight[slot_index].store(true);
    g_in_flight_since[slot_index].store(xTaskGetTickCount());
  }
  if (!subscribe_node(node) && slot_index < kMaxNodes) {
    g_in_flight[slot_index].store(false);
    g_in_flight_since[slot_index].store(0);
  }
}

// ---- the worker -------------------------------------------------------------------------------

void handle_report(const Report& report) {
  // Owned exclusively by worker_task; kept static to stay off the 3 KB task stack.
  static Node s_report_node;
  bool found = false;
  if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
  for (std::size_t i = 0; i < g_node_count; ++i) {
    if (g_nodes[i].node_id == report.node_id) {
      s_report_node = g_nodes[i];
      found = true;
      break;
    }
  }
  if (g_mu != nullptr) xSemaphoreGive(g_mu);
  if (!found) return;

  // Which attribute of which entity the reading belongs to. The matching is
  // core::matter::match_report — the function the host tests cover.
  const core::matter::ReportMatch match = core::matter::match_report(
      s_report_node.entities, s_report_node.entity_count, report.endpoint, report.cluster, report.path);
  if (!match.found) {
    // A path we did not subscribe to. Not an error: the device may have
    // answered a report that covers a cluster the hub does not model.
    return;
  }

  core::matter::MatterValue mv;
  if (report.kind == 1) {
    mv.boolean = report.boolean;
  } else if (report.kind == 2) {
    mv.signed_int = report.signed_value;
  } else {
    mv.unsigned_int = report.unsigned_value;
  }
  hubproto::Value value{};
  if (!core::matter::to_hub(match.attr, mv, value)) {
    // The device marked the reading invalid (a temperature of 0x8000, say).
    // The hub's units reject it, and an invalid reading is better than a
    // wrong one.
    ESP_LOGW(kTag, "rejected report node=0x%016llx ep=%u cluster=0x%04lx attr=0x%04lx -> hub_attr=0x%02x (kind=%u)",
             static_cast<unsigned long long>(report.node_id),
             static_cast<unsigned>(report.endpoint),
             static_cast<unsigned long>(report.cluster),
             static_cast<unsigned long>(report.path),
             static_cast<unsigned>(match.attr),
             static_cast<unsigned>(report.kind));
    return;
  }
  ESP_LOGI(kTag, "report node=0x%016llx ep=%u cluster=0x%04lx attr=0x%04lx -> entity=0x%04x hub_attr=0x%02x",
           static_cast<unsigned long long>(report.node_id),
           static_cast<unsigned>(report.endpoint),
           static_cast<unsigned long>(report.cluster),
           static_cast<unsigned long>(report.path),
           static_cast<unsigned>(match.entity_id),
           static_cast<unsigned>(match.attr));
  publish_state(match.entity_id, match.attr, value);
}

void identify_impl(const IdentifyReq& req) {
  const std::uint64_t node_id = req.node_id;
  const std::uint16_t endpoint = req.endpoint;
  const std::uint16_t seconds = req.seconds;

  const chip::FabricIndex fabric = ensure_controller_fabric();
  if (fabric == chip::kUndefinedFabricIndex) {
    ESP_LOGW(kTag, "identify: controller fabric unavailable (node 0x%016llx)",
             static_cast<unsigned long long>(node_id));
    return;
  }
  esp_matter::controller::set_fabric_index(fabric);

  // If we have a live SRP address (or saved NVS address), hand it as fallback
  // so Thread devices in .default.service.arpa. are reachable even without an
  // active CASE session. Copy only the address fields to keep stack usage tiny.
  std::uint8_t fb_ipv6[16] = {};
  std::uint16_t fb_port = 0;
  bool fb_used = lookup_srp(node_id, fb_ipv6, fb_port);
  if (!fb_used) {
    if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
    for (std::size_t i = 0; i < g_node_count; ++i) {
      if (g_nodes[i].node_id == node_id && g_nodes[i].addr_used) {
        std::memcpy(fb_ipv6, g_nodes[i].addr_ipv6, 16);
        fb_port = g_nodes[i].addr_port;
        fb_used = true;
        break;
      }
    }
    if (g_mu != nullptr) xSemaphoreGive(g_mu);
  }
  chip::AddressResolve::ResolveResult fallback;
  const bool have_fallback = fb_used && build_fallback_addr(node_id, fb_ipv6, fb_port, fallback);
  if (have_fallback) {
    const chip::ScopedNodeId peer(node_id, fabric);
    chip::Optional<chip::AddressResolve::ResolveResult> fallback_opt(fallback);
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    auto* mgr = chip::Server::GetInstance().GetCASESessionManager();
#if CHIP_DEVICE_CONFIG_ENABLE_AUTOMATIC_CASE_RETRIES
    mgr->FindOrEstablishSession(peer, nullptr, nullptr, /*attemptCount=*/1, /*onRetry=*/nullptr,
                                chip::TransportPayloadCapability::kMRPPayload, fallback_opt);
#else
    mgr->FindOrEstablishSession(peer, nullptr, nullptr,
                                chip::TransportPayloadCapability::kMRPPayload, fallback_opt);
#endif
  }

  core::matter::WritePlan plan = core::matter::to_matter_identify(seconds);
  plan.endpoint = endpoint;
  char json[32] = {};
  std::snprintf(json, sizeof(json), "{\"0:U16\":%u}", static_cast<unsigned>(seconds));

  esp_err_t err = ESP_FAIL;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    err = esp_matter::controller::send_invoke_cluster_command(
        node_id, plan.endpoint, plan.cluster, plan.id, json);
  }
  if (err == ESP_OK) {
    ESP_LOGI(kTag, "identify: sent to node 0x%016llx ep %u for %u s",
             static_cast<unsigned long long>(node_id),
             static_cast<unsigned>(plan.endpoint),
             static_cast<unsigned>(seconds));
  } else {
    ESP_LOGW(kTag, "identify: node 0x%016llx ep %u failed: %s",
             static_cast<unsigned long long>(node_id),
             static_cast<unsigned>(plan.endpoint),
             esp_err_to_name(err));
  }
}

void worker_task(void* /*arg*/) {
  for (;;) {
    IdentifyReq ireq;
    while (g_identify_q != nullptr && xQueueReceive(g_identify_q, &ireq, 0) == pdTRUE) {
      identify_impl(ireq);
    }
    Report report;
    if (xQueueReceive(g_queue, &report, pdMS_TO_TICKS(100)) == pdTRUE) {
      handle_report(report);
    }
  }
}

// The task that keeps trying.
//
// A Matter sensor is sleepy: it answers a DNS-SD query minutes later, so the
// attempt made at boot finds nothing — the device was still asleep. This task
// repeats the attempt until the subscription comes up (and then stops: CHIP
// keeps the subscription alive on its own afterwards).
//
// The interval is a compromise: a sleepy sensor's poll cycle is measured in
// minutes, so asking more often than that buys nothing, and the DNS-SD
// traffic is not free. The first retries are quick (a device that is awake
// answers at once), then it settles into the slow pace.
void retry_task(void* /*arg*/) {
  // Owned exclusively by retry_task; kept static to stay off the 3 KB task stack.
  static Node s_retry_node;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(kRetryIntervalMs));
    bool retry_any = false;
    for (std::size_t i = 0; i < kMaxNodes; ++i) {
      s_retry_node = Node{};
      if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
      if (i < g_node_count) s_retry_node = g_nodes[i];
      if (g_mu != nullptr) xSemaphoreGive(g_mu);

      if (s_retry_node.node_id == 0) continue;
      const TickType_t now = xTaskGetTickCount();
      if (g_in_flight[i].load()) {
        const TickType_t since = g_in_flight_since[i].load();
        if (since != 0 && (now - since) >= pdMS_TO_TICKS(kInFlightTimeoutMs)) {
          ESP_LOGW(kTag, "subscription attempt to node 0x%016llx timed out; retrying",
                   static_cast<unsigned long long>(s_retry_node.node_id));
          g_in_flight[i].store(false);
          g_in_flight_since[i].store(0);
        } else {
          continue;
        }
      }
      if (g_subscribed[i].load()) {
        const TickType_t last = g_last_report_tick[i].load();
        if (last != 0 && (now - last) >= pdMS_TO_TICKS(kStaleReportMs)) {
          ESP_LOGW(kTag, "node 0x%016llx has sent no reports for %u s; re-subscribing",
                   static_cast<unsigned long long>(s_retry_node.node_id),
                   static_cast<unsigned>((now - last) * portTICK_PERIOD_MS / 1000));
          g_subscribed[i].store(false);
        } else {
          continue;
        }
      }
      retry_any = true;
      ESP_LOGI(kTag, "retrying the subscription to node 0x%016llx",
               static_cast<unsigned long long>(s_retry_node.node_id));
      open_and_subscribe(i, s_retry_node);
    }
    if (!retry_any) {
      // Everything is subscribed to (or already in flight, or removed). The
      // task can sleep longer — but it must not die: a subscription can end
      // later (the device rebooted, the mesh changed), and the callback that
      // clears the flag must be able to bring it back.
      vTaskDelay(pdMS_TO_TICKS(kRetryIdleMs));
    }
  }
}

}  // namespace

std::size_t start(core::Bus* bus, const Node* nodes, std::size_t count) {
  if (g_started) return 0;
  g_started = true;
  g_bus = bus;
  g_mu = xSemaphoreCreateMutex();

  if (nodes == nullptr || count == 0) return 0;
  g_node_count = (count > kMaxNodes) ? kMaxNodes : count;
  std::memcpy(g_nodes, nodes, sizeof(Node) * g_node_count);

  g_queue = xQueueCreate(kQueueLength, sizeof(Report));
  g_identify_q = xQueueCreate(4, sizeof(IdentifyReq));
  if (g_queue == nullptr || g_identify_q == nullptr) {
    ESP_LOGE(kTag, "no memory for the subscription queues");
    return 0;
  }
  if (xTaskCreate(worker_task, "matter_sub", 6144, nullptr, 4, nullptr) != pdPASS) {
    ESP_LOGE(kTag, "could not create the subscription worker");
    return 0;
  }
  if (xTaskCreate(retry_task, "matter_retry", 3072, nullptr, 3, nullptr) != pdPASS) {
    ESP_LOGE(kTag, "could not create the retry task: a sleepy device may never be reached");
    return 0;
  }

  std::size_t subscribed = 0;
  for (std::size_t i = 0; i < g_node_count; ++i) {
    if (g_nodes[i].node_id == 0) continue;
    open_and_subscribe(i, g_nodes[i]);
    ++subscribed;
  }
  ESP_LOGI(kTag, "subscribed to %u Matter node(s)", static_cast<unsigned>(subscribed));
  return subscribed;
}

void remove_node(std::uint64_t node_id) {
  if (!g_started || node_id == 0) return;
  if (g_mu != nullptr) xSemaphoreTake(g_mu, portMAX_DELAY);
  for (std::size_t i = 0; i < g_node_count; ++i) {
    if (g_nodes[i].node_id == node_id) {
      g_nodes[i] = Node{};
      g_subscribed[i].store(false);
      g_in_flight[i].store(false);
      g_in_flight_since[i].store(0);
      g_last_report_tick[i].store(0);
      ESP_LOGI(kTag, "removed Matter node 0x%016llx from subscriptions",
               static_cast<unsigned long long>(node_id));
      break;
    }
  }
  if (g_mu != nullptr) xSemaphoreGive(g_mu);
}

bool identify(std::uint64_t node_id, std::uint16_t endpoint, std::uint16_t seconds) {
  if (!g_started || node_id == 0 || g_identify_q == nullptr) return false;
  const IdentifyReq req{node_id, endpoint, seconds};
  if (xQueueSend(g_identify_q, &req, 0) != pdTRUE) {
    ESP_LOGW(kTag, "identify: queue full for node 0x%016llx",
             static_cast<unsigned long long>(node_id));
    return false;
  }
  return true;
}

}  // namespace matter_subscription
