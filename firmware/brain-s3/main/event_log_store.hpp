// firmware/brain-s3/main/event_log_store.hpp — the event history on the flash
//
// The RAM ring (`core::EventRing`) answers the app's `history` while the hub is
// up, but it is empty after a reboot: the `boot` event — the one that says
// *why* the hub restarted — is the first thing it drops, and a person who asks
// "what happened yesterday?" gets nothing.
//
// This file puts the same events on the flash, so the history survives a
// restart. The portable half (the codec, the bounded file and the sink) is
// `core/event_store.hpp`; this is the part that knows about ESP-IDF.
//
// Where the events live: a dedicated `events` partition (see the partition
// tables). NVS was not an option: it is 24 KB and already holds the Wi-Fi
// credentials, the web token, the names, the rooms, the rules, the schedules,
// the scenes and the desired state — and NVS wears out, while a history is
// written over and over.
//
// How often it is written: in batches, not per event. A flash cell wears out
// after ~100 000 erase cycles, and a busy home makes hundreds of events a day;
// the store writes once a minute and on `boot`/`panic`, so a crash loses at
// most the last minute.

#ifndef FIRMWARE_BRAIN_S3_EVENT_LOG_STORE_HPP
#define FIRMWARE_BRAIN_S3_EVENT_LOG_STORE_HPP

#include <cstddef>
#include <cstdint>

#include "core/event_log.hpp"
#include "core/event_store.hpp"
#include "esp_partition.h"

namespace keystone {

// A `core::BlobStore` over a raw flash partition.
//
// The partition is written in one go (the whole file), so a write is an erase
// plus a program of the used part. The erase is what wears the cell out, and
// that is why the brain batches its writes.
class PartitionBlob final : public core::BlobStore {
 public:
  PartitionBlob() = default;

  // Find the `events` partition. Returns false when the flashed partition
  // table has none (an image flashed with the old table) — the history then
  // stays in RAM only.
  //
  // The lookup is by the label; the subtype is the custom one (0x40 in the
  // CSV), which is the fallback if the label was ever lost.
  bool begin(const char* label = "events") {
    part_ = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
    if (part_ == nullptr) {
      part_ = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                       static_cast<esp_partition_subtype_t>(0x40), nullptr);
    }
    return part_ != nullptr;
  }

  bool ready() const { return part_ != nullptr; }
  std::size_t capacity() const override { return part_ == nullptr ? 0 : part_->size; }

  std::size_t read(std::size_t offset, std::uint8_t* out, std::size_t len) override {
    if (part_ == nullptr || offset >= part_->size) return 0;
    if (len > part_->size - offset) len = part_->size - offset;
    if (esp_partition_read(part_, offset, out, len) != ESP_OK) return 0;
    return len;
  }

  bool write(std::size_t offset, const std::uint8_t* data, std::size_t len) override {
    if (part_ == nullptr) return false;
    if (offset + len > part_->size) return false;
    if (len == 0) return true;
    // Erase only the part that is written: an erase is sector-granular (4 KB
    // on the S3), so erasing the whole partition would cost 16 times more
    // wear than it needs to.
    //
    // The header and the records go out as ONE write — two writes into the
    // same sector would mean the second one erases the first.
    const std::size_t sector = 4096;
    const std::size_t first = offset / sector;
    const std::size_t last = (offset + len - 1) / sector;
    for (std::size_t s = first; s <= last; ++s) {
      if (esp_partition_erase_range(part_, s * sector, sector) != ESP_OK) return false;
    }
    if (esp_partition_write(part_, offset, data, len) != ESP_OK) return false;
    return true;
  }

 private:
  const esp_partition_t* part_ = nullptr;
};

}  // namespace keystone

#endif  // FIRMWARE_BRAIN_S3_EVENT_LOG_STORE_HPP
