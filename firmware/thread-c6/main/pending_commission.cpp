// See pending_commission.hpp. NVS blob format: 1 byte kind, then the raw bytes
// of the MatterPair payload. Max ~65 bytes (hubproto::kMatterMaxPayload + 1).
//
// The keystone namespace is already used by other persistent state (Wi-Fi,
// token, names, rules); the key here does not collide with any of them.

#include "pending_commission.hpp"

#include <algorithm>
#include <cstring>

#include <esp_log.h>
#include <nvs.h>

namespace {

const char* kTag = "pending-cmsr";
constexpr const char* kNvsNs = "keystone";
constexpr const char* kKey = "cmsr_q";
// The MatterPair payload is at most hubproto::kMatterMaxPayload = 64 bytes, so
// 1 byte kind + 64 bytes = 65 bytes; keep a small headroom.
constexpr std::size_t kMaxBlob = 80;

}  // namespace

namespace pending_commission {

bool put(std::uint8_t kind, const std::uint8_t* bytes, std::size_t len) {
  if (bytes == nullptr) return false;
  if (len == 0 || len + 1 > kMaxBlob) {
    ESP_LOGW(kTag, "put: payload size %u is not between 1 and %u", static_cast<unsigned>(len),
             static_cast<unsigned>(kMaxBlob - 1));
    return false;
  }
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) {
    ESP_LOGW(kTag, "put: NVS open failed");
    return false;
  }
  std::uint8_t blob[kMaxBlob];
  blob[0] = kind;
  std::memcpy(blob + 1, bytes, len);
  esp_err_t err = nvs_set_blob(h, kKey, blob, len + 1);
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK) {
    ESP_LOGW(kTag, "put: NVS write failed: %s", esp_err_to_name(err));
    return false;
  }
  ESP_LOGI(kTag, "queued a commissioning payload of %u byte(s) (kind %u) for the next boot",
           static_cast<unsigned>(len), static_cast<unsigned>(kind));
  return true;
}

bool take(std::uint8_t& out_kind, std::uint8_t* out_bytes, std::size_t cap,
          std::size_t& out_len) {
  if (out_bytes == nullptr || cap == 0) return false;
  nvs_handle_t h;
  const esp_err_t open_err = nvs_open(kNvsNs, NVS_READONLY, &h);
  if (open_err != ESP_OK) {
    // The namespace is missing (or the flash is broken). Say so: without this
    // the queued payload is silently lost, and the round trip (swap -> read ->
    // commission) turns into silence.
    ESP_LOGW(kTag, "take: cannot open the '%s' namespace: %s", kNvsNs, esp_err_to_name(open_err));
    return false;
  }
  std::uint8_t blob[kMaxBlob];
  std::size_t len = sizeof(blob);
  const esp_err_t err = nvs_get_blob(h, kKey, blob, &len);
  nvs_close(h);
  if (err != ESP_OK) {
    // ESP_ERR_NVS_NOT_FOUND is the usual case — no payload queued.
    ESP_LOGD(kTag, "take: no payload in '%s' (%s)", kKey, esp_err_to_name(err));
    return false;
  }
  if (len < 2) {
    // 1 byte kind + at least 1 byte of payload is the minimum valid blob;
    // anything shorter is corrupt. Drop it.
    ESP_LOGW(kTag, "take: a %u-byte blob is too short, dropping it", static_cast<unsigned>(len));
    clear();
    return false;
  }
  const std::size_t body = len - 1;
  if (body > cap) {
    // The caller cannot hold the payload. Leave it in NVS so a bigger buffer
    // can pick it up later — losing the queued payload would turn the whole
    // round trip (swap -> read -> commission) into silence.
    ESP_LOGW(kTag, "take: a %u-byte payload does not fit %u bytes; left in NVS",
             static_cast<unsigned>(body), static_cast<unsigned>(cap));
    return false;
  }
  out_kind = blob[0];
  std::memcpy(out_bytes, blob + 1, body);
  out_len = body;
  // The payload is NOT consumed here. The caller starts the commissioning
  // with it, and only a started attempt may erase it: the key is the only
  // copy of the bytes the phone read from the device's QR code, and the
  // attempt can still fail to start (the commissioner is busy, the CHIP
  // controller is not up yet). Erasing it here lost the payload on every such
  // attempt — the next boot had nothing to commission.
  ESP_LOGI(kTag, "read a queued commissioning payload of %u byte(s) (kind %u)",
           static_cast<unsigned>(body), static_cast<unsigned>(out_kind));
  return true;
}

void clear() {
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return;
  nvs_erase_key(h, kKey);
  nvs_commit(h);
  nvs_close(h);
}

}  // namespace pending_commission
