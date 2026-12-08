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

// esp_app_desc_t — the descriptor esp_ota_get_partition_description() reads
// out of an OTA slot to tell whether there is an image in it at all.
#include <esp_app_desc.h>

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
  ESP_LOGI(kTag, "switching to the slot %d (offset 0x%06x) and rebooting", slot,
           static_cast<unsigned>(target->address));
  const esp_err_t err = esp_ota_set_boot_partition(target);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
    return;
  }
  esp_restart();
}

// The OTA slot that is not the running one (0 or 1). Returns -1 when the chip
// does not have two OTA slots (dev builds) or the running partition is not an
// OTA one.
int other_slot() {
  const int here = current_slot();
  if (here != 0 && here != 1) return -1;
  return 1 - here;
}

// Is there an image in that OTA slot at all? The slot may be empty (a board
// that was flashed with the server image alone), and switching to an empty
// slot would reboot into nothing.
bool slot_has_image(int slot) {
  const esp_partition_t* part =
      (slot == 0) ? esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr)
                   : esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
  if (part == nullptr) return false;
  esp_app_desc_t desc{};
  return esp_ota_get_partition_description(part, &desc) == ESP_OK;
}

void go_home() {
  const int home = home_slot();
  const int here = current_slot();
  ESP_LOGI(kTag, "go_home: the home slot is %d, we run from %d", home, here);
  if (home < 0) {
    // The server image records which slot it booted from, so that the
    // commissioner knows where to come back to. If the key is not there, the
    // server image has never run — and the slot we came from IS the server
    // image (the commissioner is only ever entered by switching away from it).
    // So the other slot is where home is.
    const int other = other_slot();
    if (other >= 0 && slot_has_image(other)) {
      ESP_LOGW(kTag, "no home slot recorded: the other slot (%d) has an image — going there", other);
      switch_to_slot(other);
      return;
    }
    ESP_LOGW(kTag, "no home slot recorded: staying in the commissioner image");
    return;
  }
  if (home == here) {
    ESP_LOGW(kTag, "the home slot is the one we are running from");
    return;
  }
  switch_to_slot(home);
}

bool switch_to_other() {
  const int other = other_slot();
  if (other < 0) {
    ESP_LOGW(kTag, "this chip has no 'other' OTA slot to switch to");
    return false;
  }
  const esp_partition_t* target =
      (other == 0) ? esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr)
                   : esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
  if (target == nullptr) {
    ESP_LOGE(kTag, "there is no OTA slot %d", other);
    return false;
  }
  // The target has a valid image only once something has been written there.
  // A fresh board carrying the server image alone has an empty ota_1, and
  // esp_ota_set_boot_partition refuses an empty slot — we must not reboot
  // into nothing, so the caller gets a failure to report back to the brain.
  const esp_err_t err = esp_ota_set_boot_partition(target);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_ota_set_boot_partition(slot %d): %s", other, esp_err_to_name(err));
    return false;
  }
  ESP_LOGI(kTag, "switching to the slot %d and rebooting", other);
  esp_restart();
  return true;  // unreachable, but keeps the compiler quiet
}

}  // namespace image_slots
