// The commissioner mode of the co-processor.
//
// The hub does not carry Matter any more (brain-s3 has no CHIP stack — that
// was what ate the DRAM the plugin runtime needs). The Matter devices are
// added by this chip instead: the brain pushes the commissioner image into the
// other OTA slot, the chip boots into it, commissions the device over BLE (with
// the Thread dataset from its own OpenThread instance), and then switches back
// to the server image.
//
// What this file is: the glue between the CHIP controller (commissioner.cpp)
// and the co-processor's ordinary life (the UART link to the brain, the Thread
// network, the OTA slots).
//
// Two ways the brain talks to it:
//   - MatterPair (brain -> chip): the bytes the phone read from the device's
//     QR code. The commissioning starts.
//   - MatterResult (chip -> brain): how far the attempt got.
//
// The devices' entities and states go to the brain as the pseudo-chip 0x03 —
// the same frames the brain used to produce itself.
//
// This file is compiled into the COMMISSIONER image only: it uses the CHIP
// controller (esp_matter_controller_client.h), which the server image does not
// link — there the Matter server and the bridge are in charge instead. The
// OTA-slot bookkeeping both images need lives in image_slots.cpp.

#include <cstring>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <openthread/dataset.h>
#include <openthread/instance.h>

#include <esp_openthread.h>
#include <esp_openthread_lock.h>
#include <esp_matter.h>
#include <esp_matter_controller_client.h>

#include "commissioner.hpp"
#include "hubproto/version.hpp"
#include "image_slots.hpp"
#include "matter_paa.hpp"

namespace {

const char* kTag = "cmsr-mode";

// The fabric this commissioner administers. Fabric 1 is the hub's; the node ids
// are the ones the hub hands out.
constexpr std::uint64_t kNodeId = 112233;
constexpr std::uint64_t kFabricId = 1;
constexpr std::uint16_t kUdpPort = 5580;

core::Bus* g_bus = nullptr;

// The Matter pseudo-chip id: the devices this commissioner holds in the
// fabric. The brain expects them under this id (it used to produce them
// itself).
hubproto::Header matter_header(hubproto::MsgType type, std::uint16_t entity, std::uint16_t seq) {
  hubproto::Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = type;
  h.chip_id = commissioner::kChipId;
  h.entity_id = entity;
  h.seq = seq;
  return h;
}

// The commissioner publishes into the brain as chip 0x03.
void commissioner_sink(void* ctx, const hubproto::Header& h, const std::uint8_t* payload,
                       std::size_t len) {
  auto* bus = static_cast<core::Bus*>(ctx);
  if (bus == nullptr) return;
  bus->publish(h, payload, len);
}

// The Thread dataset the device needs comes from this chip's own network —
// the same one the co-processor lends to the hub. No asking anybody.
bool commissioner_dataset(void* /*ctx*/, std::uint8_t* out, std::size_t cap, std::size_t& len,
                          std::uint32_t /*timeout_ms*/) {
  otInstance* ot = esp_openthread_get_instance();
  if (ot == nullptr) {
    ESP_LOGW(kTag, "no OpenThread instance: the device would refuse the network");
    return false;
  }
  static otOperationalDatasetTlvs tlvs{};
  esp_openthread_lock_acquire(portMAX_DELAY);
  const otError err = otDatasetGetActiveTlvs(ot, &tlvs);
  esp_openthread_lock_release();
  if (err != OT_ERROR_NONE || tlvs.mLength == 0) {
    ESP_LOGW(kTag, "no active Thread dataset (err %d)", static_cast<int>(err));
    return false;
  }
  if (tlvs.mLength > cap) {
    ESP_LOGW(kTag, "the dataset is %u bytes, the frame holds %u", static_cast<unsigned>(tlvs.mLength),
             static_cast<unsigned>(cap));
    return false;
  }
  std::memcpy(out, tlvs.mTlvs, tlvs.mLength);
  len = tlvs.mLength;
  ESP_LOGI(kTag, "using our own Thread dataset (%u bytes)", static_cast<unsigned>(len));
  return true;
}

// Set when the attempt is over (the device was added, or it failed).
volatile bool g_attempt_over = false;

// How long to wait before going back to the server image: the final report
// has to reach the brain, and the brain has to pass it on to the app.
constexpr std::uint32_t kHomeDelayMs = 8000;

// The task that brings the server image back. It cannot run in the progress
// callback: that one runs on CHIP's own task, and blocking it would stall the
// stack.
void home_task(void* /*arg*/) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(500));
    if (!g_attempt_over) continue;
    ESP_LOGI(kTag, "the attempt is over: going back to the server image");
    vTaskDelay(pdMS_TO_TICKS(kHomeDelayMs));
    image_slots::go_home();
    vTaskDelete(nullptr);
  }
}

// How far the attempt got — to the brain, which relays it to the app.
void commissioner_progress(void* /*ctx*/, hubproto::MatterState state, hubproto::MatterCode code,
                           std::uint16_t entity) {
  if (g_bus == nullptr) return;
  hubproto::MatterResult res{};
  res.state = state;
  res.code = code;
  res.entity_id = entity;
  std::uint8_t buf[16];
  auto r = hubproto::encode_matter_result(res, buf, sizeof(buf));
  if (r.ok) {
    g_bus->publish(matter_header(hubproto::MsgType::MatterResult, entity, 0), buf, r.len);
  }
  ESP_LOGI(kTag, "commissioning: state=%u code=%u entity=0x%04x", static_cast<unsigned>(state),
           static_cast<unsigned>(code), static_cast<unsigned>(entity));
  if (state == hubproto::MatterState::Done || state == hubproto::MatterState::Failed) {
    g_attempt_over = true;
  }
}

}  // namespace

namespace commissioner {

// Bring the CHIP controller up and start the worker. Called from the
// co-processor's main, after the Thread network is up (the dataset comes from
// it).
bool mode_start(core::Bus* bus) {
  g_bus = bus;
  if (!start(bus, commissioner_sink, commissioner_dataset, commissioner_progress)) {
    ESP_LOGE(kTag, "the commissioner's worker did not start");
    return false;
  }
  if (xTaskCreate(home_task, "cmsr_home", 3072, nullptr, 3, nullptr) != pdPASS) {
    ESP_LOGE(kTag, "could not create the task that brings the server image back");
  }

  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    auto& client = esp_matter::controller::matter_controller_client::get_instance();
    esp_err_t err = client.init(kNodeId, kFabricId, kUdpPort);
    if (err != ESP_OK) {
      ESP_LOGE(kTag, "the CHIP controller did not come up: %s", esp_err_to_name(err));
      return false;
    }
    // The PAA trust store has to be in place before setup_commissioner():
    // that is where esp-matter reads it.
    matter_install_paa_trust_store();
    err = client.setup_commissioner();
    if (err != ESP_OK) {
      ESP_LOGE(kTag, "setup_commissioner failed: %s", esp_err_to_name(err));
      return false;
    }
    controller_ready();
  }
  ESP_LOGI(kTag, "the Matter commissioner is up (node %llu, fabric %llu)",
           static_cast<unsigned long long>(kNodeId), static_cast<unsigned long long>(kFabricId));
  return true;
}

// The brain asked us to commission a device (MatterPair).
void mode_commission(std::uint8_t kind, const std::uint8_t* bytes, std::size_t len) {
  const Start s = commission_payload(kind, bytes, len);
  switch (s) {
    case Start::kStarted:
      ESP_LOGI(kTag, "the commissioning started (kind %u, %u bytes)", static_cast<unsigned>(kind),
               static_cast<unsigned>(len));
      break;
    case Start::kNotReady:
      ESP_LOGW(kTag, "the commissioner is not up yet");
      break;
    case Start::kBusy:
      ESP_LOGW(kTag, "another attempt is running");
      break;
    case Start::kNoSetupHash:
      ESP_LOGW(kTag, "the payload carries no setup passcode (kind %u) — only a QR code can start PASE",
               static_cast<unsigned>(kind));
      break;
    case Start::kBadPayload:
      ESP_LOGW(kTag, "the payload is not a setup payload we can read");
      break;
  }
}

// Back to the server image.
void mode_go_home() { image_slots::go_home(); }

}  // namespace commissioner
