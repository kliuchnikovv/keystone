// See ble_setup.hpp. On-demand NimBLE GAP advert + GATT service with
// info, wifi_scan, apply, and abort characteristics. All wire payloads use
// core::app::ble so the protocol matches the host-tested codec byte-for-byte.
#include "ble_setup.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "core/ble_onboarding.hpp"
#include "core/json.hpp"

namespace ble_setup {
namespace {

constexpr const char* kTag = "ble_setup";

// 128-bit UUIDs for the Keystone setup service and its characteristics:
//   service    8e4f0001-7d68-4a0e-aa1c-5d39ba6bb870
//   info       8e4f0002-7d68-4a0e-aa1c-5d39ba6bb870
//   wifi_scan  8e4f0003-7d68-4a0e-aa1c-5d39ba6bb870
//   apply      8e4f0004-7d68-4a0e-aa1c-5d39ba6bb870
//   abort      8e4f0005-7d68-4a0e-aa1c-5d39ba6bb870
// NimBLE wants the bytes little-endian (reversed from ASCII order).
constexpr ble_uuid128_t kSvcSetupUuid = BLE_UUID128_INIT(
    0x70, 0xb8, 0x6b, 0xba, 0x39, 0x5d, 0x1c, 0xaa,
    0x0e, 0x4a, 0x68, 0x7d, 0x01, 0x00, 0x4f, 0x8e);
constexpr ble_uuid128_t kChrInfoUuid = BLE_UUID128_INIT(
    0x70, 0xb8, 0x6b, 0xba, 0x39, 0x5d, 0x1c, 0xaa,
    0x0e, 0x4a, 0x68, 0x7d, 0x02, 0x00, 0x4f, 0x8e);
constexpr ble_uuid128_t kChrScanUuid = BLE_UUID128_INIT(
    0x70, 0xb8, 0x6b, 0xba, 0x39, 0x5d, 0x1c, 0xaa,
    0x0e, 0x4a, 0x68, 0x7d, 0x03, 0x00, 0x4f, 0x8e);
constexpr ble_uuid128_t kChrApplyUuid = BLE_UUID128_INIT(
    0x70, 0xb8, 0x6b, 0xba, 0x39, 0x5d, 0x1c, 0xaa,
    0x0e, 0x4a, 0x68, 0x7d, 0x04, 0x00, 0x4f, 0x8e);
constexpr ble_uuid128_t kChrAbortUuid = BLE_UUID128_INIT(
    0x70, 0xb8, 0x6b, 0xba, 0x39, 0x5d, 0x1c, 0xaa,
    0x0e, 0x4a, 0x68, 0x7d, 0x05, 0x00, 0x4f, 0x8e);

std::atomic<bool> g_running{false};
std::atomic<std::uint16_t> g_conn_handle{BLE_HS_CONN_HANDLE_NONE};
// Which connection wrote the pending `apply`. The request is handled later, on the main
// loop, and by then the peer may be gone and another one connected — the token must never
// follow the handle instead of the phone that asked for it.
//
// The handle alone cannot say that: the stack hands a new connection the number a closed one
// had, so a peer that reconnects — or a different peer that takes the freed slot — looks
// identical to the one that asked. Every connection therefore gets a number of its own that
// is never reused, and that is what a request is bound to.
std::atomic<std::uint16_t> g_apply_conn{BLE_HS_CONN_HANDLE_NONE};
std::atomic<std::uint32_t> g_conn_gen{0};   // bumped for every connection, never reused
std::atomic<std::uint32_t> g_apply_gen{0};  // the one that wrote the pending apply, 0 = none
std::uint16_t g_scan_val_handle = 0;
std::uint16_t g_apply_val_handle = 0;

char g_name[32] = "keystone";
char g_fp[80] = "";
char g_hub_key[65] = "";  // the hub's Noise channel key, hex; empty until it has one
char g_mac[24] = "";
char g_fw[32] = "";
char g_wifi_ssid[core::kMaxSsidLen + 1] = "";
std::uint8_t g_addr_type = 0;

Callbacks g_cb{};

std::atomic<bool> g_scan_pending{false};
std::atomic<bool> g_apply_pending{false};
std::atomic<bool> g_disconnected{false};
std::atomic<bool> g_abort_pending{false};
core::app::ble::ApplyRequest g_apply_req{};
SemaphoreHandle_t g_req_mu = nullptr;

// ---- Helpers ----------------------------------------------------------------

bool read_mbuf_bytes(const os_mbuf* om, char* out, std::size_t cap, std::size_t& out_len) {
  out_len = 0;
  if (om == nullptr || out == nullptr || cap == 0) return false;
  std::uint16_t copied = 0;
  const std::uint16_t pkt_len = OS_MBUF_PKTLEN(om);
  if (pkt_len >= cap) return false;
  if (ble_hs_mbuf_to_flat(om, out, cap - 1, &copied) != 0) return false;
  out[copied] = '\0';
  out_len = copied;
  return true;
}

void send_notify(std::uint16_t val_handle, const char* data, std::size_t len) {
  const std::uint16_t conn = g_conn_handle.load();
  if (conn == BLE_HS_CONN_HANDLE_NONE || val_handle == 0 || data == nullptr || len == 0) return;
  os_mbuf* om = ble_hs_mbuf_from_flat(data, static_cast<std::uint16_t>(len));
  if (om == nullptr) return;
  const int rc = ble_gatts_notify_custom(conn, val_handle, om);
  if (rc != 0) {
    ESP_LOGW(kTag, "notify failed: rc=%d (handle=%u)", rc, static_cast<unsigned>(val_handle));
  }
}

// ---- GATT access callbacks --------------------------------------------------

int on_info_read(std::uint16_t /*conn_handle*/, std::uint16_t /*attr_handle*/,
                 ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_UNLIKELY;

  char payload[320];
  core::app::ble::HubInfo info;
  info.model = "keystone";
  info.fw = g_fw;
  info.mac = g_mac;
  info.name = g_name;
  info.fp = g_fp;
  info.hub_key = g_hub_key;
  info.ssid = g_wifi_ssid;
  const std::size_t n = core::app::ble::write_info(info, payload, sizeof(payload));
  if (n == 0) return BLE_ATT_ERR_INSUFFICIENT_RES;

  const int rc = os_mbuf_append(ctxt->om, payload, n);
  return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

int on_scan_write(std::uint16_t /*conn_handle*/, std::uint16_t /*attr_handle*/,
                  ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
  char body[128];
  std::size_t len = 0;
  if (!read_mbuf_bytes(ctxt->om, body, sizeof(body), len)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

  core::BasicJsonReader<16> reader;
  if (!reader.parse(body, len)) return BLE_ATT_ERR_UNLIKELY;
  const core::app::Outcome o = core::app::ble::parse_scan_request(reader);
  if (!o.ok) return BLE_ATT_ERR_UNLIKELY;

  g_scan_pending.store(true);
  ESP_LOGI(kTag, "wifi_scan requested over BLE");
  return 0;
}

int on_apply_write(std::uint16_t conn_handle, std::uint16_t /*attr_handle*/,
                   ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
  char body[256];
  std::size_t len = 0;
  if (!read_mbuf_bytes(ctxt->om, body, sizeof(body), len)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

  core::BasicJsonReader<16> reader;
  core::app::ble::ApplyRequest req{};
  const bool parsed = reader.parse(body, len);
  const core::app::Outcome o =
      parsed ? core::app::ble::parse_apply_request(reader, req)
             : core::app::Outcome::fail(core::app::Err::BadArgs, "invalid json");
  if (!o.ok) {
    char nb[128];
    const std::size_t nn = core::app::ble::write_apply_status(
        nb, sizeof(nb), core::app::ble::ApplyStage::Failed, nullptr, nullptr,
        o.msg[0] != '\0' ? o.msg : "bad args");
    if (nn > 0) send_notify(g_apply_val_handle, nb, nn);
    return BLE_ATT_ERR_UNLIKELY;
  }

  if (g_req_mu != nullptr) xSemaphoreTake(g_req_mu, portMAX_DELAY);
  g_apply_conn.store(conn_handle);
  g_apply_gen.store(g_conn_gen.load());
  g_apply_req = req;
  if (g_req_mu != nullptr) xSemaphoreGive(g_req_mu);
  std::memset(&req, 0, sizeof(req));
  g_apply_pending.store(true);

  char nb[64];
  const std::size_t nn = core::app::ble::write_apply_status(
      nb, sizeof(nb), core::app::ble::ApplyStage::Joining, nullptr, nullptr, nullptr);
  if (nn > 0) send_notify(g_apply_val_handle, nb, nn);
  ESP_LOGI(kTag, "apply requested over BLE");
  return 0;
}

int on_abort_write(std::uint16_t /*conn_handle*/, std::uint16_t /*attr_handle*/,
                   ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
  if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
  char body[64];
  std::size_t len = 0;
  if (!read_mbuf_bytes(ctxt->om, body, sizeof(body), len)) return 0;

  if (core::app::ble::is_empty_abort(body, len)) {
    g_abort_pending.store(true);
    ESP_LOGI(kTag, "abort requested over BLE");
    return 0;
  }
  core::BasicJsonReader<8> reader;
  if (reader.parse(body, len) && core::app::ble::is_abort_request(reader)) {
    g_abort_pending.store(true);
    ESP_LOGI(kTag, "abort requested over BLE");
  }
  return 0;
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
    {
        .uuid = &kChrScanUuid.u,
        .access_cb = on_scan_write,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 0,
        .val_handle = &g_scan_val_handle,
        .cpfd = nullptr,
    },
    {
        // The Wi-Fi password goes up this characteristic and the hub's token comes back down
        // it, so it is the one that must not be readable by anyone listening in range: an
        // encrypted link is required, which makes the stack pair before the first write.
        // "Just works" pairing stops a passive listener, not an active man in the middle —
        // that is what the button press at the hub is for.
        .uuid = &kChrApplyUuid.u,
        .access_cb = on_apply_write,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_NOTIFY,
        .min_key_size = 16,
        .val_handle = &g_apply_val_handle,
        .cpfd = nullptr,
    },
    {
        .uuid = &kChrAbortUuid.u,
        .access_cb = on_abort_write,
        .arg = nullptr,
        .descriptors = nullptr,
        .flags = BLE_GATT_CHR_F_WRITE,
        .min_key_size = 0,
        .val_handle = nullptr,
        .cpfd = nullptr,
    },
    {},
};

const ble_gatt_svc_def kSvcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &kSvcSetupUuid.u,
        .includes = nullptr,
        .characteristics = kChrs,
    },
    {},
};

// ---- Advertising ------------------------------------------------------------

void advertise() {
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
  rc = ble_gap_adv_start(
      g_addr_type, nullptr, BLE_HS_FOREVER, &params,
      [](ble_gap_event* ev, void*) -> int {
        switch (ev->type) {
          case BLE_GAP_EVENT_CONNECT:
            g_conn_gen.fetch_add(1);  // a connection of its own; no request may outlive it
            if (ev->connect.status == 0) {
              g_conn_handle.store(ev->connect.conn_handle);
              ESP_LOGI(kTag, "central connected (handle=%u)",
                       static_cast<unsigned>(ev->connect.conn_handle));
            } else {
              advertise();
            }
            break;
          case BLE_GAP_EVENT_DISCONNECT:
            g_conn_handle.store(BLE_HS_CONN_HANDLE_NONE);
  g_apply_conn.store(BLE_HS_CONN_HANDLE_NONE);
  g_apply_gen.store(0);
            g_apply_conn.store(BLE_HS_CONN_HANDLE_NONE);
            g_apply_gen.store(0);
            g_apply_pending.store(false);  // a request its asker abandoned is not a request
            std::memset(&g_apply_req, 0, sizeof(g_apply_req));
            g_disconnected.store(true);
            ESP_LOGI(kTag, "central disconnected (reason=%d)", ev->disconnect.reason);
            if (g_running.load()) advertise();
            break;
          default:
            break;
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

void set_hub_key(const char* hex) {
  if (hex != nullptr) std::snprintf(g_hub_key, sizeof(g_hub_key), "%s", hex);
  else g_hub_key[0] = '\0';
}

void set_hub_name(const char* name) {
  if (name != nullptr && name[0] != '\0') {
    std::snprintf(g_name, sizeof(g_name), "%s", name);
  }
}

void set_mac(const char* mac) {
  if (mac != nullptr) {
    std::snprintf(g_mac, sizeof(g_mac), "%s", mac);
  } else {
    g_mac[0] = '\0';
  }
}

void set_fw_version(const char* fw) {
  if (fw != nullptr) {
    std::snprintf(g_fw, sizeof(g_fw), "%s", fw);
  } else {
    g_fw[0] = '\0';
  }
}

void set_wifi_ssid(const char* ssid) {
  if (ssid != nullptr) {
    std::snprintf(g_wifi_ssid, sizeof(g_wifi_ssid), "%s", ssid);
  } else {
    g_wifi_ssid[0] = '\0';
  }
}

void set_callbacks(const Callbacks& cb) { g_cb = cb; }

std::uint32_t apply_gen() { return g_apply_gen.load(); }

bool conn_live(std::uint32_t gen) {
  if (gen == 0 || gen != g_conn_gen.load()) return false;  // that connection is over
  const std::uint16_t conn = g_apply_conn.load();
  if (conn == BLE_HS_CONN_HANDLE_NONE) return false;
  ble_gap_conn_desc desc{};
  if (ble_gap_conn_find(conn, &desc) != 0) return false;  // gone
  return desc.sec_state.encrypted && desc.sec_state.key_size >= 16;
}

void notify_apply_status(core::app::ble::ApplyStage stage,
                         const char* ip_or_null,
                         const char* name_or_null,
                         const char* error_or_null,
                         const char* token_or_null) {
  if (!g_running.load()) return;
  // A status carrying the token goes to the connection that asked for it, and only while
  // that link is still up and encrypted. Anything else — the peer dropped, a new central
  // took the handle, encryption never happened — and the token stays on the hub.
  const std::uint16_t target = g_apply_conn.load();
  if (token_or_null != nullptr && !conn_live(g_apply_gen.load())) {
    ESP_LOGW(kTag, "withholding the token: the phone that asked is gone or the link is not encrypted");
    stage = core::app::ble::ApplyStage::Failed;
    error_or_null = "the secure link to this phone was lost; pair again";
    token_or_null = nullptr;
    ip_or_null = nullptr;
    name_or_null = nullptr;
  }
  char buf[256];
  const std::size_t n = core::app::ble::write_apply_status(
      buf, sizeof(buf), stage, ip_or_null, name_or_null, error_or_null, token_or_null);
  if (n == 0) return;
  const std::uint16_t conn = target != BLE_HS_CONN_HANDLE_NONE ? target : g_conn_handle.load();
  if (conn == BLE_HS_CONN_HANDLE_NONE || g_apply_val_handle == 0) return;
  os_mbuf* om = ble_hs_mbuf_from_flat(buf, static_cast<std::uint16_t>(n));
  if (om == nullptr) return;
  const int rc = ble_gatts_notify_custom(conn, g_apply_val_handle, om);
  if (rc != 0) ESP_LOGW(kTag, "notify failed: rc=%d", rc);
}

void poll() {
  if (!g_running.load()) return;

  if (g_disconnected.exchange(false) && g_cb.on_disconnect != nullptr) g_cb.on_disconnect();

  if (g_abort_pending.exchange(false)) {
    if (g_cb.on_abort != nullptr) g_cb.on_abort();
    return;
  }

  if (g_scan_pending.exchange(false) && g_cb.on_scan != nullptr) {
    static core::app::ble::Network nets[16];
    const std::size_t total = g_cb.on_scan(nets, 16);
    char frame[core::app::ble::kFrameBudget + 32];
    std::size_t i = 0;
    unsigned idx = 0;
    while (i < total) {
      std::size_t taken = 0;
      const std::size_t n = core::app::ble::write_scan_frame(
          frame, sizeof(frame), idx, false, nets + i, total - i, taken);
      if (n == 0 || taken == 0) break;
      send_notify(g_scan_val_handle, frame, n);
      i += taken;
      ++idx;
    }
    std::size_t taken = 0;
    const std::size_t n =
        core::app::ble::write_scan_frame(frame, sizeof(frame), idx, true, nullptr, 0, taken);
    if (n > 0) send_notify(g_scan_val_handle, frame, n);
    ESP_LOGI(kTag, "wifi_scan sent %u network(s) in %u frame(s)",
             static_cast<unsigned>(total), idx + 1);
  }

  if (g_apply_pending.exchange(false) && g_cb.on_apply != nullptr) {
    core::app::ble::ApplyRequest req{};
    if (g_req_mu != nullptr) xSemaphoreTake(g_req_mu, portMAX_DELAY);
    req = g_apply_req;
    std::memset(&g_apply_req, 0, sizeof(g_apply_req));
    if (g_req_mu != nullptr) xSemaphoreGive(g_req_mu);
    g_cb.on_apply(req.ssid, req.password, req.token, req.keep_wifi);
    std::memset(&req, 0, sizeof(req));
  }
}

bool start() {
  if (g_running.load()) return true;
  if (g_req_mu == nullptr) g_req_mu = xSemaphoreCreateMutex();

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
  // LE Secure Connections, so the link is encrypted with an ECDH key rather than the legacy
  // pairing one. No display and no keypad on the hub, so this is "just works": it keeps a
  // passive listener out but cannot prove who is on the other end. The person's press on the
  // BOOT button is what authorises the pairing; this only keeps the token off the air.
  ble_hs_cfg.sm_sc = 1;
  ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
  ble_hs_cfg.sm_bonding = 1;
  ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
  ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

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

  g_conn_handle.store(BLE_HS_CONN_HANDLE_NONE);
  g_apply_conn.store(BLE_HS_CONN_HANDLE_NONE);
  g_apply_gen.store(0);
  g_scan_pending.store(false);
  g_apply_pending.store(false);
  g_abort_pending.store(false);

  nimble_port_freertos_init(host_task);
  g_running.store(true);
  ESP_LOGI(kTag, "BLE setup service is up — advertising as '%s'", g_name);
  return true;
}

void stop() {
  if (!g_running.load()) return;
  g_running.store(false);
  g_conn_handle.store(BLE_HS_CONN_HANDLE_NONE);
  g_apply_conn.store(BLE_HS_CONN_HANDLE_NONE);
  g_apply_gen.store(0);
  ble_gap_adv_stop();
  int rc = nimble_port_stop();
  if (rc == 0) {
    nimble_port_deinit();
  } else {
    ESP_LOGW(kTag, "nimble_port_stop: rc=%d (leaving the stack up)", rc);
  }
  ESP_LOGI(kTag, "BLE setup service stopped");
}

bool running() noexcept { return g_running.load(); }

}  // namespace ble_setup
