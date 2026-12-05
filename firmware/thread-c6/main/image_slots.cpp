// The two OTA slots of the co-processor and the swap between them.
//
// See image_slots.hpp for what this is. Both images need it: the server image
// writes the note about its own slot, the commissioner image reads it and
// switches back when it is done.
//
// It is deliberately free of Matter, CHIP and Wi-Fi: it is only the boot slot.

#include "image_slots.hpp"

#include <cstdint>

#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <nvs.h>

namespace {

const char* kTag = "img-slots";

// NVS: which OTA slot holds the image this chip must go back to when the
// commissioning is done. The server image writes it at every boot; the
// commissioner image reads it and switches back.
constexpr const char* kHomeSlotKey = "home_slot";
constexpr const char* kNvsNs = "keystone";

int slot_of(const esp_partition_t* part) {
  if (part == nullptr) return -1;
  if (part->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return 0;
  if (part->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return 1;
  return -1;
}

}  // namespace

namespace image_slots {

int current_slot() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  return slot_of(running);
}

int home_slot() {
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READONLY, &h) != ESP_OK) return -1;
  std::int32_t v = -1;
  nvs_get_i32(h, kHomeSlotKey, &v);
  nvs_close(h);
  return v;
}

void remember_home_slot() {
  const int slot = current_slot();
  if (slot < 0) return;
  nvs_handle_t h;
  if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) return;
  nvs_set_i32(h, kHomeSlotKey, slot);
  nvs_commit(h);
  nvs_close(h);
}

void switch_to_slot(int slot) {
  const esp_partition_t* target =
      (slot == 0) ? esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr)
                   : esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
  if (target == nullptr) {
    ESP_LOGE(kTag, "there is no OTA slot %d", slot);
    return;
  }
  const esp_err_t err = esp_ota_set_boot_partition(target);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
    return;
  }
  ESP_LOGI(kTag, "switching to the slot %d and rebooting", slot);
  esp_restart();
}

void go_home() {
  const int home = home_slot();
  if (home < 0) {
    ESP_LOGW(kTag, "no home slot recorded: staying in the commissioner image");
    return;
  }
  if (home == current_slot()) {
    ESP_LOGW(kTag, "the home slot is the one we are running from");
    return;
  }
  switch_to_slot(home);
}

}  // namespace image_slots
