// Stage 0 of the commissioner-on-C6 experiment (docs/commissioner-swap.md,
// docs/matter-backlog.md §10 fork F2).
//
// Question: can a Matter commissioner (esp_matter::start + CHIP controller
// singleton + setup_commissioner) fit into an ESP32-C6's SRAM at all? The C6
// has 512 KB total SRAM, no PSRAM, so the controller singleton (~130 KB in
// `.bss` on brain-s3 via EXT_RAM_BSS_ATTR + PSRAM) lands in internal BSS here.
//
// This file bootstraps nothing else: no Wi-Fi, no BLE, no Thread, no UART to
// the brain. Just the Matter stack coming up, so the boot log shows:
//   heap after esp_matter::start
//   heap after setup_commissioner
//   largest contiguous block
// — enough to say whether the path is alive at all.

#include <cstdio>
#include <cstring>
#include <inttypes.h>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>

#include <esp_matter.h>
#include <esp_matter_client.h>
#include <esp_matter_controller_client.h>
#include <esp_matter_controller_pairing_command.h>
#include <lib/core/CHIPError.h>

#include "crypto_selftest.hpp"
#include "matter_paa.hpp"

namespace {

constexpr const char* kTag = "cmsr-c6";

void log_heap(const char* where) {
    const std::size_t free_internal =
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const std::size_t largest_internal =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const std::size_t min_ever_internal =
        heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    ESP_LOGI(kTag,
             "heap %s: free %u B, largest %u B, lowest-ever %u B",
             where, static_cast<unsigned>(free_internal),
             static_cast<unsigned>(largest_internal),
             static_cast<unsigned>(min_ever_internal));
}

// CHIP calls this when there are events to forward to the app. Stage 0
// has nothing to do with them: the hook exists so esp_matter::start()
// has something to pass.
void matter_event_cb(const chip::DeviceLayer::ChipDeviceEvent* /*event*/,
                     intptr_t /*arg*/) {}

// ---- Stage 1: the commissioning itself ------------------------------------
//
// The IKEA TIMMERFLOTTE we target: node id 4660, setup pin 39441506,
// discriminator 569 (0x0239 — the short discriminator the sensor's
// advertisement carries).
//
// The passcode comes from the device's label: the sensor regenerates its
// commissioning data when it is factory-reset (a long press on its button),
// and then the old passcode is silently wrong — CHIP says "Failed to verify
// peer's MAC. This can happen when setup code is incorrect" and the PASE fails
// with CHIP_ERROR_INVALID_PASE_PARAMETER. The label code "0379-862-4074" is a
// valid Matter manual code whose passcode is 39441506; the discriminator comes
// from the BLE advertisement (0x0239 = 569).
constexpr std::uint64_t kNodeId = 4660;
constexpr std::uint32_t kPinCode = 39441506;
constexpr std::uint16_t kDiscriminator = 569;

void on_pase_complete(CHIP_ERROR error) {
    if (error == CHIP_NO_ERROR) {
        ESP_LOGI(kTag, "PASE session establishment success");
    } else {
        ESP_LOGW(kTag, "PASE failed: %s", chip::ErrorStr(error));
    }
    log_heap("after PASE");
}

void on_commissioned(chip::ScopedNodeId peer) {
    ESP_LOGI(kTag, "Commissioning success with node 0x%016llx",
             static_cast<unsigned long long>(peer.GetNodeId()));
    log_heap("after commissioning");
}

void on_commission_failed(chip::ScopedNodeId /*peer*/, CHIP_ERROR error,
                          chip::Controller::CommissioningStage stage,
                          std::optional<chip::Credentials::AttestationVerificationResult> /*extra*/) {
    ESP_LOGW(kTag, "commissioning failed at stage %u: %s",
             static_cast<unsigned>(stage), chip::ErrorStr(error));
    log_heap("after the failure");
}

void set_callbacks() {
    esp_matter::controller::pairing_command_callbacks_t callbacks{};
    callbacks.pase_callback = &on_pase_complete;
    callbacks.commissioning_success_callback = &on_commissioned;
    callbacks.commissioning_failure_callback = &on_commission_failed;
    callbacks.unpair_complete_callback = nullptr;
    esp_matter::controller::pairing_command::get_instance().set_callbacks(callbacks);
}

// Stop a commissioning attempt that is still hanging around.
//
// CHIP does not report OnPairingComplete when the device never connected (the
// rendezvous cleanup leaves the delegate registered), so the NEXT attempt is
// refused: the scan never starts again and the SDK answers "There is already
// a pairing process" (esp_err 259). The way out is to stop the pairing and
// drop the delegate before every attempt — the same thing brain-s3 does.
void abort_pairing_locked() {
    auto& client = esp_matter::controller::matter_controller_client::get_instance();
    auto* commissioner = client.get_commissioner();
    if (commissioner == nullptr) return;
    if (commissioner->GetPairingDelegate() == nullptr) return;
    const CHIP_ERROR err = commissioner->StopPairing(kNodeId);
    ESP_LOGI(kTag, "stopped the previous pairing: %s", chip::ErrorStr(err));
    commissioner->RegisterPairingDelegate(nullptr);
}

// The BLE commissioning scan runs for ~60 s. The device (TIMMERFLOTTE) has to
// be in its pairing mode during that window — it stops advertising BLE once
// it is commissioned. So we simply keep trying.
void commissioning_task(void* /*arg*/) {
    vTaskDelay(pdMS_TO_TICKS(10000));  // let the stack settle
    for (unsigned attempt = 1;; ++attempt) {
        ESP_LOGI(kTag, "commissioning attempt %u: scanning for the device (60 s)",
                 attempt);
        {
            esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
            abort_pairing_locked();
            set_callbacks();
            // The dataset is empty on purpose: the Thread network is Stage 2.
            // The chain BLE -> PASE -> attestation -> NOC still runs, and it is
            // the part that costs RAM.
            const esp_err_t err = esp_matter::controller::pairing_ble_thread(
                kNodeId, kPinCode, kDiscriminator, nullptr, 0);
            if (err != ESP_OK) {
                ESP_LOGW(kTag, "cannot start the commissioning: %s",
                         esp_err_to_name(err));
            }
        }
        log_heap("after the attempt started");
        // Wait for the scan to end (60 s) plus a margin, then try again.
        vTaskDelay(pdMS_TO_TICKS(70000));
    }
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(kTag, "commissioner-c6 Stage 0: a Matter commissioner on bare C6");
    // The crypto self-test lives in the shared crypto_selftest component.
    keystone::crypto_self_test(kTag);
    log_heap("at app_main entry");

    // NVS is a hard dependency of CHIP (it stores fabric data).
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "NVS was out of pages or had a new version; erasing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    log_heap("after nvs_flash_init");

    // Bring up the Matter stack. On brain-s3 this is where ~140 KB of internal
    // DRAM goes (static CHIP objects allocated by the SDK's init path).
    err = esp_matter::start(&matter_event_cb);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "esp_matter::start FAILED: 0x%" PRIx32, static_cast<uint32_t>(err));
        // Not aborting: let the measurements print, so we at least see how
        // much the partial init cost.
    } else {
        ESP_LOGI(kTag, "esp_matter::start OK");
    }
    log_heap("after esp_matter::start");

    // Create the controller + commissioner. On brain-s3 the singleton lives
    // in PSRAM (EXT_RAM_BSS_ATTR + CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY).
    // On this C6 there is no PSRAM — EXT_RAM_BSS_ATTR falls back to a no-op
    // and the singleton lands in internal BSS. That is the whole test.
    //
    // Fabric 1 / node 112233 are placeholders (same as brain-s3).
    {
        // The CHIP stack must be locked while it is driven from the app
        // thread. Without the lock the stack aborts with
        // "Chip stack locking error at 'src/inet/InetLayer.h:98'. Code is
        // unsafe/racy" — that is what the first build did (brain-s3 has the
        // same lock around the same two calls).
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);

        auto& client = esp_matter::controller::matter_controller_client::get_instance();
        err = client.init(/*node_id=*/112233, /*fabric_id=*/1, /*udp_port=*/5580);
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "client.init FAILED: 0x%" PRIx32, static_cast<uint32_t>(err));
        } else {
            ESP_LOGI(kTag, "client.init OK");
        }
        log_heap("after client.init");

        // PAA trust store MUST be installed before setup_commissioner().
        matter_install_paa_trust_store();
        log_heap("after PAA install");

        err = client.setup_commissioner();
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "setup_commissioner FAILED: 0x%" PRIx32, static_cast<uint32_t>(err));
        } else {
            ESP_LOGI(kTag, "setup_commissioner OK — controller is up");
        }
        log_heap("after setup_commissioner");
    }

    // The commissioning runs in its own task; the main loop only watches the
    // heap. A 2 s heartbeat is short enough to catch a dip during the BLE
    // handshake (the BLE controller wants one ~30 KB contiguous block).
    //
    // The task needs a generous stack: the PASE handshake with a software
    // P-256 (MBEDTLS_HARDWARE_ECC=n) uses a lot of it — with 3 KB the chip
    // died with "Stack protection fault" before the first scan.
    if (xTaskCreate(commissioning_task, "cmsr_task", 12288, nullptr, 5, nullptr) != pdPASS) {
        ESP_LOGE(kTag, "could not create the commissioning task");
    }

    for (unsigned i = 0;; ++i) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        char where[32];
        std::snprintf(where, sizeof(where), "heartbeat %u (2s)", i + 1);
        log_heap(where);
    }
}
