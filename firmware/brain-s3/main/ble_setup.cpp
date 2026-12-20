// See ble_setup.hpp. Stage 3a: NimBLE on-demand init, advert, GATT with one `info`
// characteristic. The payload is built by core::app::ble::write_info() so the same
// wire format is host-tested.
#include "ble_setup.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_mac.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "core/ble_onboarding.hpp"

namespace ble_setup {
namespace {

constexpr const char* kTag = "ble_setup";

// 128-bit UUIDs for the Keystone setup service and its characteristics.
// Generated once; picked out of the random space so a BLE scanner can't
// confuse us with Matter's 0xFFF6 service.
//   service    8e4f0001-7d68-4a0e-aa1c-5d39ba6bb870
//   info       8e4f0002-7d68-4a0e-aa1c-5d39ba6bb870
// (wifi_scan, apply, abort UUIDs reserved for stage 3b: ...0003, 0004, 0005)
//
// NimBLE wants the bytes little-endian (reversed from the ASCII order above).
constexpr ble_uuid128_t kSvcSetupUuid = BLE_UUID128_INIT(
    0x70, 0xb8, 0x6b, 0xba, 0x39, 0x5d, 0x1c, 0xaa,
    0x0e, 0x4a, 0x68, 0x7d, 0x01, 0x00, 0x4f, 0x8e);
constexpr ble_uuid128_t kChrInfoUuid = BLE_UUID128_INIT(
    0x70, 0xb8, 0x6b, 0xba, 0x39, 0x5d, 0x1c, 0xaa,
    0x0e, 0x4a, 0x68, 0x7d, 0x02, 0x00, 0x4f, 0x8e);

std::atomic<bool> g_running{false};
char g_name[32] = "keystone";
char g_fp[80] = "";
std::uint8_t g_addr_type = 0;

// ---- GATT access callback ----------------------------------------------------

int on_info_read(std::uint16_t /*conn_handle*/, std::uint16_t /*attr_handle*/,
                 ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_UNLIKELY;

  // Build the HubInfo payload. Firmware version is read from the running app descriptor
  // when it is available; otherwise we leave it empty — stage 3b can fill it from main.cpp.
  char payload[256];
  core::app::ble::HubInfo info;
  info.model = "keystone";
  info.fw = "";       // TODO(stage 3b): plumb from main.cpp
  info.mac = "";      // TODO(stage 3b): same
  info.name = g_name;
  info.fp = g_fp;
  const std::size_t n = core::app::ble::write_info(info, payload, sizeof(payload));
  if (n == 0) return BLE_ATT_ERR_INSUFFICIENT_RES;

  const int rc = os_mbuf_append(ctxt->om, payload, n);
  return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

const ble_gatt_chr_def kChrs[] = {
    {
        .uuid = &kChrInfoUuid.u,
        .access_cb = on_info_read,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_READ,
        .min_key_size = 0,
        .val_handle = nullptr,
        .cpfd = nullptr,
    },
    {0},
};
const ble_gatt_svc_def kSvcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &kSvcSetupUuid.u,
        .includes = nullptr,
        .characteristics = kChrs,
    },
    {0},
};

// ---- Advertising ------------------------------------------------------------

void advertise() {
  // Legacy BLE advert is 31 B. Flags (3) + 128-bit UUID (18) = 21 B, so the
  // name ("Keystone-XXXX", 15 B with headers) is pushed into the scan response.
  ble_hs_adv_fields fields = {};
  fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
  fields.uuids128 = const_cast<ble_uuid128_t*>(&kSvcSetupUuid);
  fields.num_uuids128 = 1;
  fields.uuids128_is_complete = 1;

  int rc = ble_gap_adv_set_fields(&fields);
  if (rc != 0) {
    ESP_LOGE(kTag, "set adv fields: rc=%d", rc);
    return;
  }

  ble_hs_adv_fields rsp = {};
  rsp.name = reinterpret_cast<const std::uint8_t*>(g_name);
  rsp.name_len = static_cast<std::uint8_t>(std::strlen(g_name));
  rsp.name_is_complete = 1;
  rc = ble_gap_adv_rsp_set_fields(&rsp);
  if (rc != 0) {
    ESP_LOGE(kTag, "set rsp fields: rc=%d", rc);
    return;
  }

  ble_gap_adv_params params = {};
  params.conn_mode = BLE_GAP_CONN_MODE_UND;
  params.disc_mode = BLE_GAP_DISC_MODE_GEN;
  rc = ble_gap_adv_start(g_addr_type, nullptr, BLE_HS_FOREVER, &params,
                        [](ble_gap_event* ev, void*) -> int {
                          if (ev->type == BLE_GAP_EVENT_DISCONNECT) {
                            // Re-advertise so the next phone can connect.
                            advertise();
                          }
                          return 0;
                        },
                        nullptr);
  if (rc != 0) ESP_LOGE(kTag, "adv start: rc=%d", rc);
}

void on_sync() {
  int rc = ble_hs_id_infer_auto(0, &g_addr_type);
  if (rc != 0) {
    ESP_LOGE(kTag, "infer address: rc=%d", rc);
    return;
  }
  advertise();
}

void on_reset(int reason) {
  ESP_LOGW(kTag, "host reset, reason=%d", reason);
}

void host_task(void*) {
  nimble_port_run();
  nimble_port_freertos_deinit();
}

}  // namespace

void set_fingerprint(const char* fp) {
  if (fp != nullptr) {
    std::snprintf(g_fp, sizeof(g_fp), "%s", fp);
  } else {
    g_fp[0] = '\0';
  }
}

void set_hub_name(const char* name) {
  if (name != nullptr && name[0] != '\0') {
    std::snprintf(g_name, sizeof(g_name), "%s", name);
  }
}

bool start() {
  if (g_running.load()) return true;

  // NVS is a NimBLE prerequisite; the brain already initialises it earlier, so this
  // is a safety net for a code path that calls us before wifi_bootstrap() did.
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    err = nvs_flash_init();
  }

  err = nimble_port_init();
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "nimble_port_init: %s", esp_err_to_name(err));
    return false;
  }

  ble_hs_cfg.sync_cb = on_sync;
  ble_hs_cfg.reset_cb = on_reset;

  ble_svc_gap_init();
  ble_svc_gatt_init();

  int rc = ble_gatts_count_cfg(kSvcs);
  if (rc != 0) {
    ESP_LOGE(kTag, "ble_gatts_count_cfg: rc=%d", rc);
    nimble_port_deinit();
    return false;
  }
  rc = ble_gatts_add_svcs(kSvcs);
  if (rc != 0) {
    ESP_LOGE(kTag, "ble_gatts_add_svcs: rc=%d", rc);
    nimble_port_deinit();
    return false;
  }
  ble_svc_gap_device_name_set(g_name);

  nimble_port_freertos_init(host_task);
  g_running.store(true);
  ESP_LOGI(kTag, "BLE setup service is up — advertising as '%s'", g_name);
  return true;
}

void stop() {
  if (!g_running.load()) return;
  // Stop advertising (best-effort) and ask the host task to exit.
  ble_gap_adv_stop();
  int rc = nimble_port_stop();
  if (rc == 0) {
    nimble_port_deinit();
  } else {
    ESP_LOGW(kTag, "nimble_port_stop: rc=%d (leaving the stack up)", rc);
  }
  g_running.store(false);
  ESP_LOGI(kTag, "BLE setup service stopped");
}

bool running() noexcept { return g_running.load(); }

}  // namespace ble_setup
