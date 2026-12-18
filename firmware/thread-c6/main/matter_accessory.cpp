// Minimal Matter accessory bring-up on the Thread host.
//
// This is the opening move of docs/matter-backlog.md § 10, fork F2: the hub
// (brain-s3) stays the commissioner; the Matter server-side stack lives here
// so Apple Home / Google Home can add the hub as one accessory and see every
// hub entity as a bridged endpoint on it.
//
// Scope right now: no bridged endpoints, no bridged-device machinery, no app-
// bridge NVS table — just root endpoint + an empty aggregator (Device Type
// 0x000E) + esp_matter::start. Two reasons:
//   1. honest RAM measurement — once start() is called, CHIP singletons land
//      in .bss and the heap moves. The `heap` console command says by how much.
//   2. prove the OpenThread / Matter coexistence works at all on this build;
//      everything else (bridged clusters, forward from the hub's bus) only
//      makes sense once a controller can even see the aggregator.
//
// Only compiled when ESP_MATTER_PATH is set (scripts/matter-build.sh); a plain
// `idf.py build` without the Matter Docker image produces a plain Thread host.

#ifdef CHIP_HAVE_CONFIG_H

#include <cstring>

#include <esp_log.h>
#include <esp_matter.h>
#include <esp_matter_endpoint.h>
#include <esp_matter_data_model_priv.h>
#include <esp_openthread_types.h>
#include <app/server/Server.h>
#include <platform/CHIPDeviceEvent.h>
#include <platform/ESP32/OpenthreadLauncher.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

// CHIP's own ways to spell the device's onboarding payload:
//   GetManualPairingCode() — the digits a person types
//   GetQRCode()             — the "MT:…" a controller scans
#include <setup_payload/OnboardingCodesUtil.h>
#include <setup_payload/SetupPayload.h>
#include <setup_payload/QRCodeSetupPayloadGenerator.h>

#include "core/bus.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"
#include "hubproto/version.hpp"
#include "matter_bridge.hpp"

namespace {

constexpr const char* kTag = "matter_accessory";

// The Identify cluster is created by every device type the bridge builds, and
// the controller's "Identify" (Apple Home's action of that name) lands here.
// For a bridged device the blink has to happen on the physical device, which is
// on the other side of the brain: matter_bridge::identify_endpoint() sends the
// request over the bus. For the hub's own endpoint there is nothing to reach
// yet — the C6's LED is not driven from here — so it is only logged.
constexpr std::uint16_t kIdentifyFallbackSeconds = 10;

// The IdentifyTime the controller asked for (Apple Home sends 60 s). The
// callback does not carry it, so read the attribute the cluster has just set.
std::uint16_t identify_seconds(uint16_t endpoint_id) {
  esp_matter::attribute_t* attr = esp_matter::attribute::get(endpoint_id, 0x0003, 0x0000);
  esp_matter_attr_val_t v = esp_matter_invalid(nullptr);
  if (attr != nullptr && esp_matter::attribute::get_val_internal(attr, &v) == ESP_OK &&
      v.type == ESP_MATTER_VAL_TYPE_UINT16 && v.val.u16 > 0) {
    return v.val.u16;
  }
  return kIdentifyFallbackSeconds;
}

esp_err_t identification_cb(esp_matter::identification::callback_type_t type, uint16_t endpoint_id,
                            uint8_t /*effect_id*/, uint8_t /*effect_variant*/, void*) {
  // STOP arrives when IdentifyTime runs out; the device has its own timer and
  // the brain's identify is one-shot, so there is nothing to cancel.
  if (type != esp_matter::identification::START) return ESP_OK;
  if (!matter_bridge::identify_endpoint(endpoint_id, identify_seconds(endpoint_id))) {
    ESP_LOGI(kTag, "identify: endpoint %u is not a bridged device (nothing to blink)",
             static_cast<unsigned>(endpoint_id));
  }
  return ESP_OK;
}

void event_cb(const ChipDeviceEvent* event, intptr_t) {
  using chip::DeviceLayer::DeviceEventType::kCommissioningComplete;
  using chip::DeviceLayer::DeviceEventType::kCommissioningWindowOpened;
  using chip::DeviceLayer::DeviceEventType::kFabricRemoved;
  switch (event->Type) {
    case kCommissioningComplete:
      ESP_LOGI(kTag, "commissioning complete");
      break;
    case kCommissioningWindowOpened:
      ESP_LOGI(kTag, "commissioning window opened");
      break;
    case kFabricRemoved:
      if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0) {
        auto& mgr = chip::Server::GetInstance().GetCommissioningWindowManager();
        if (!mgr.IsCommissioningWindowOpen()) {
          const chip::ChipError err = mgr.OpenBasicCommissioningWindow(
              chip::System::Clock::Seconds16(300),
              chip::CommissioningWindowAdvertisement::kDnssdOnly);
          if (err != CHIP_NO_ERROR) {
            // ChipError is a class, not an enum: Format() is the sanctioned way
            // to print it (the same call CHIP's own logs use).
            ESP_LOGW(kTag, "could not open the commissioning window: %" CHIP_ERROR_FORMAT,
                     err.Format());
          }
        }
      }
      break;
    default:
      break;
  }
}

}  // namespace

// Called from main.cpp after the Thread host is up (OT started, BR on, mDNS
// hostname set). esp_matter::start will try to initialise the Thread stack
// itself; the host's init runs first, and CHIP's own `InitThreadStack` is
// expected to notice the stack is already there and attach to it. If it does
// not, the call fails and the chip keeps serving as a plain Thread host.
//
// `bus` is the link to the brain: the bridge (matter_bridge.cpp) sends its
// COMMANDs through it, and the brain mirrors the DECLARE/STATE frames of the
// Zigbee chip to us.
// Read the device's own onboarding payload out of CHIP: the manual pairing
// code (the digits a person types into Apple Home) and the QR payload (the
// "MT:…" a controller scans).
//
// CHIP keeps the passcode in its config and spells it two ways:
//   GetManualPairingCode() → "34970112332" (10 bare digits)
//   GetQRCode()             → "MT:Y.K9042C00KA0648G00" (base38 of the packed payload)
//
// The QR payload is what a controller that scans one needs; the manual code is
// what a person types when the controller has no camera (or the app shows it
// as text).  Both are asked of CHIP every time — the window can be reopened,
// and asking is cheaper than caching it across a reboot.
//
// The rendezvous flags say how the device can be found: it has no Bluetooth
// (that is deliberate — it costs 426 KB of flash), so the phone finds it over
// DNS-SD and types the code.  The QR payload still names the same device.
extern "C" bool matter_read_onboarding(char* code_buf, std::size_t code_cap,
                                       char* qr_buf, std::size_t qr_cap) {
  if (code_buf == nullptr || qr_buf == nullptr || code_cap == 0 || qr_cap == 0) return false;
  code_buf[0] = '\0';
  qr_buf[0] = '\0';

  // The flags the accessory can be found by: on the network (the Thread border
  // router reflects the SRP record onto Wi-Fi) and over Thread.  No BLE.
  constexpr chip::RendezvousInformationFlags kRendezvous(
      chip::RendezvousInformationFlag::kOnNetwork, chip::RendezvousInformationFlag::kThread);

  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    // The manual code: at most kManualSetupLongCodeCharLength characters plus
    // the check digit and the '\0'.
    char manual[chip::kManualSetupLongCodeCharLength + 2] = {0};
    chip::MutableCharSpan manual_span(manual, sizeof(manual));
    const chip::ChipError err = GetManualPairingCode(manual_span, kRendezvous);
    if (err != CHIP_NO_ERROR) {
      // ChipError is a class, not an enum: Format() is the sanctioned way to
      // print it (the same call CHIP's own logs use).
      ESP_LOGW(kTag, "could not read the manual pairing code: %" CHIP_ERROR_FORMAT, err.Format());
      return false;
    }
    const std::size_t manual_len = std::strlen(manual);
    // CHIP's constant counts the *digits* of the code; the string it writes
    // carries one more — the check digit on the end ("34970112332" is ten
    // digits and a check digit).  So the short code is one character longer
    // than the constant, and that is the length to compare against.
    constexpr std::size_t kShortCodeChars =
        static_cast<std::size_t>(chip::kManualSetupShortCodeCharLength) + 1;
    const bool is_short_code = manual_len == kShortCodeChars;
    // The grouped form is two characters longer than the bare digits.
    const std::size_t grouped = is_short_code ? manual_len + 2 : manual_len;
    if (grouped + 1 > code_cap) {
      ESP_LOGW(kTag, "the manual pairing code does not fit the buffer");
      return false;
    }
    // CHIP writes the code as bare digits ("34970112332"); the Home app's
    // "More options" field wants the grouped form ("3497-0112-332"), which is
    // the 11 bare digits grouped 4-4-3: a dash after the 4th digit and after
    // the 8th.  (An earlier version wrote {4, 9} here; that groups as 4-5-2
    // and gives "3497-01123-32", which Apple Home refuses.)
    if (is_short_code) {
      static constexpr std::size_t kDashAfter[] = {4, 8};
      std::size_t out = 0;
      std::size_t src = 0;
      std::size_t dash = 0;
      while (src < manual_len) {
        if (dash < sizeof(kDashAfter) / sizeof(kDashAfter[0]) && src == kDashAfter[dash]) {
          code_buf[out++] = '-';
          ++dash;
        }
        code_buf[out++] = manual[src++];
      }
      code_buf[out] = '\0';
    } else {
      std::memcpy(code_buf, manual, manual_len + 1);
    }

    // The QR payload: the base38 of the packed onboarding payload.
    char qr[chip::QRCodeBasicSetupPayloadGenerator::kMaxQRCodeBase38RepresentationLength + 1] = {0};
    chip::MutableCharSpan qr_span(qr, sizeof(qr));
    const chip::ChipError qerr = GetQRCode(qr_span, kRendezvous);
    if (qerr != CHIP_NO_ERROR) {
      // The QR payload is a convenience — the manual code is the one a person
      // needs, so its absence is not fatal.
      ESP_LOGW(kTag, "could not read the QR payload: %" CHIP_ERROR_FORMAT, qerr.Format());
      qr[0] = '\0';
    }
    const std::size_t qr_len = std::strlen(qr);
    if (qr_len + 1 > qr_cap) {
      ESP_LOGW(kTag, "the QR payload does not fit the buffer");
      qr[0] = '\0';
    } else {
      std::memcpy(qr_buf, qr, qr_len + 1);
    }
  }
  return true;
}

// Open a commissioning window so another administrator can join the hub's
// fabric: a phone in Apple Home. The accessory has no BLE (that is deliberate
// — it costs 426 KB of flash), so the phone finds it over DNS-SD (the Border
// Router reflects the SRP record onto Wi-Fi) and types the setup code.
//
// The code is the device's own, read out of CHIP — the accessory runs on the
// esp-matter test DAC (vendor 0xFFF1, product 0x8000, discriminator 3840, PIN
// 20202021), so it is 3497-0112-332, but it is asked of CHIP rather than
// written here.
//
// The window is opened by the accessory itself and not by the brain: the
// brain's Matter worker waits for a CASE session with this chip, and while
// the chip keeps rebooting (the Pi's USB current cap) that worker never
// gets to answer.
//
// This is a CHIP call, and it is made from the task that owns the window
// (matter_share_request below) — not from the task the request arrives on.
// See the note there: the UART task's stack is far too small for this path.
extern "C" int matter_open_commissioning_window(std::uint16_t seconds) {
  chip::ChipError err;
  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    auto& mgr = chip::Server::GetInstance().GetCommissioningWindowManager();
    err = mgr.OpenBasicCommissioningWindow(chip::System::Clock::Seconds16(seconds),
                                           chip::CommissioningWindowAdvertisement::kDnssdOnly);
  }
  if (err != CHIP_NO_ERROR) {
    printf("could not open the commissioning window: %s\n", err.Format());
    return -1;
  }
  printf("commissioning window open for %u s\n", static_cast<unsigned>(seconds));
  return 0;
}

// ---- the task that opens the window ------------------------------------------
//
// Opening the window is CHIP's work, and CHIP's path to the advertisement is
// deep: the DIS layer takes the advertised services down and puts them back,
// and the DNS-SD stack builds the SRP records on the way.  That does not fit
// into the 2.5 KB stack of the UART task the request arrives on — the chip
// died there with a load access fault (the core dump showed the UART task's
// stack completely full) — so the work happens in a task of its own, with a
// stack CHIP can breathe in.
//
// The same task reads the setup code out of CHIP and answers the brain, so
// the whole answer is produced in one place, off the bus's task.

namespace {

// The stack the window task gets.  CHIP's own task runs with 15 KB
// (CONFIG_CHIP_TASK_STACK_SIZE) and does the same kind of work.
constexpr std::uint32_t kShareTaskStack = 12288;

// The request the bus handler leaves for the task.  One at a time: a second
// request while the first is being served replaces it (the window it opens is
// the same one anyway).
struct ShareRequest {
  std::uint16_t seconds = 0;
  std::uint32_t req_id = 0;
  bool pending = false;
};

ShareRequest g_request;
SemaphoreHandle_t g_share_mu = nullptr;
TaskHandle_t g_share_task = nullptr;
core::Bus* g_share_bus = nullptr;

// The answer goes to the brain under the Matter pseudo-chip's id (0x03) — the
// same one the commissioning reports use.  The brain accepts the share answer
// from exactly that id, and a frame under any other id is dropped without a
// word (the app then sits on "opening…" until the hub's own deadline).
void publish_share_code(std::uint16_t seconds, std::uint32_t req_id,
                        const char* code, const char* qr) {
  if (g_share_bus == nullptr) return;
  std::uint8_t buf[hubproto::kMatterShareCodePayloadMax];
  const auto enc = hubproto::encode_matter_share_code(seconds, req_id, code, qr, buf, sizeof(buf));
  if (!enc.ok) {
    ESP_LOGW(kTag, "matter.share: the code does not fit a frame");
    return;
  }
  hubproto::Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = hubproto::MsgType::MatterShareCode;
  h.chip_id = hubproto::kChipIdMatter;
  h.boot_id = hubproto::kMatterBootId;
  g_share_bus->publish(h, buf, enc.len);
}

void share_task(void* /*arg*/) {
  for (;;) {
    // Sleep until the bus handler leaves a request.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    std::uint16_t seconds = 0;
    std::uint32_t req_id = 0;
    if (g_share_mu != nullptr) {
      xSemaphoreTake(g_share_mu, portMAX_DELAY);
      if (g_request.pending) {
        seconds = g_request.seconds;
        req_id = g_request.req_id;
        g_request.pending = false;
      }
      xSemaphoreGive(g_share_mu);
    }

    // The window first: it is what the phone waits for.
    if (matter_open_commissioning_window(seconds) != 0) {
      ESP_LOGW(kTag, "matter.share: the window did not open");
      continue;
    }
    // The code is the device's own, and only CHIP knows it: the app needs
    // both the digits to type and the payload to scan, so both are read out
    // of CHIP and sent back to the brain.
    char code[hubproto::kMatterShareCodeMaxLen + 1] = {0};
    char qr[hubproto::kMatterShareQrMaxLen + 1] = {0};
    if (!matter_read_onboarding(code, sizeof(code), qr, sizeof(qr))) {
      ESP_LOGW(kTag, "matter.share: could not read the onboarding payload — sending the code alone");
      qr[0] = '\0';
    }
    publish_share_code(seconds, req_id, code, qr);
    ESP_LOGI(kTag, "matter.share: the window is open, code=%s", code);
  }
}

}  // namespace

// Start the task that owns the commissioning window.
extern "C" void matter_share_start(core::Bus* bus) {
  g_share_bus = bus;
  g_share_mu = xSemaphoreCreateMutex();
  if (g_share_mu == nullptr) {
    ESP_LOGE(kTag, "matter.share: could not create the mutex");
    return;
  }
  if (xTaskCreate(share_task, "matter_share", kShareTaskStack, nullptr, 4, &g_share_task) != pdPASS) {
    ESP_LOGE(kTag, "matter.share: could not create the task");
    g_share_task = nullptr;
  }
}

// The bus handler's part: leave the request for the task and go back.  The
// CHIP calls happen there, not here — the UART task's stack is 2.5 KB, and
// this path needs more than that.
extern "C" void matter_share_request(std::uint16_t seconds, std::uint32_t req_id) {
  if (g_share_mu == nullptr || g_share_task == nullptr) return;
  xSemaphoreTake(g_share_mu, portMAX_DELAY);
  g_request.seconds = seconds;
  g_request.req_id = req_id;
  g_request.pending = true;
  xSemaphoreGive(g_share_mu);
  xTaskNotifyGive(g_share_task);
}

extern "C" void matter_accessory_start(core::Bus* bus, std::uint8_t boot_id) {
  using namespace esp_matter;

  node::config_t node_config;
  // The bridge's PRE_UPDATE hook is the one that forwards a controller's
  // write to the brain (matter_bridge.cpp).
  node_t* n = node::create(&node_config, matter_bridge::attribute_update_cb, identification_cb);
  if (n == nullptr) {
    ESP_LOGE(kTag, "node::create failed");
    return;
  }

  endpoint::aggregator::config_t agg_conf;
  endpoint_t* agg = endpoint::aggregator::create(n, &agg_conf, ENDPOINT_FLAG_NONE, nullptr);
  if (agg == nullptr) {
    ESP_LOGE(kTag, "aggregator::create failed");
    return;
  }
  ESP_LOGI(kTag, "aggregator endpoint id=%u",
           static_cast<unsigned>(endpoint::get_id(agg)));

  // CHIP wants the OpenThread platform config before it touches the stack —
  // its launcher asserts on a null pointer (OpenthreadLauncher.cpp:197).
  //
  // We are the ones who brought OpenThread up (main.cpp calls
  // esp_openthread_start()), so CHIP's own esp_openthread_init() will answer
  // ESP_ERR_INVALID_STATE ("OpenThread platform already initialized"); CHIP
  // treats that as "already initialised" and attaches to the running instance
  // instead of creating a second one. The config below is therefore only a
  // formality — but it must be valid and it must outlive the call, so it is
  // static. The port settings match ours (dataset in "nvs").
  //
  // The values are the ones main.cpp's thread_start() hands to
  // esp_openthread_start(): native radio, no host (the radio is the chip
  // itself), the dataset in "nvs". IDF 5.5 has no
  // ESP_OPENTHREAD_DEFAULT_*_CONFIG macros any more, so they are spelled out.
  static esp_openthread_platform_config_t ot_config = {
      .radio_config = {
          .radio_mode = RADIO_MODE_NATIVE,
      },
      .host_config = {
          .host_connection_mode = HOST_CONNECTION_MODE_NONE,
      },
      .port_config = {
          .storage_partition_name = "nvs",
          .netif_queue_size = 10,
          .task_queue_size = 10,
      },
  };
  const esp_err_t cfg_err = set_openthread_platform_config(&ot_config);
  if (cfg_err != ESP_OK) {
    ESP_LOGE(kTag, "set_openthread_platform_config failed: %d", static_cast<int>(cfg_err));
    return;
  }

  const esp_err_t err = esp_matter::start(event_cb);
  if (err != ESP_OK) {
    ESP_LOGE(kTag, "esp_matter::start failed: %d", static_cast<int>(err));
    return;
  }
  ESP_LOGI(kTag, "Matter accessory up");

  // The bridge: the registry entities the brain announces become bridged
  // endpoints under the aggregator (docs/matter-backlog.md § 10, Stage B).
  //
  // The endpoints of a previous run come back from NVS first, before anything
  // else: a controller that connects while the list is still short does not
  // see a device it knew about, drops its record of it, and recreates the
  // accessory in the Default Room without its automations (see
  // docs/matter-backlog.md § "Rooms in Apple Home").
  //
  // The restore has to be after esp_matter::start(): the DNS-SD server — the
  // thing that makes the bridge visible to a controller — is brought up by
  // CHIP's own event handler, and that handler is registered inside
  // esp_matter::start(). So the bridge cannot be found on the network before
  // it, and the endpoints are back before the first controller sees it.
  const esp_err_t berr = matter_bridge::start(bus, n, endpoint::get_id(agg), boot_id);
  if (berr != ESP_OK) {
    ESP_LOGE(kTag, "the Matter bridge did not come up: %d", static_cast<int>(berr));
  }

  // The task that opens the commissioning window for another controller
  // (Apple Home, Google Home …).  It is started here because it needs the
  // bus: the answer goes to the brain over it.
  matter_share_start(bus);
}

#else  // !CHIP_HAVE_CONFIG_H — plain Thread host build

extern "C" void matter_accessory_start(core::Bus*, std::uint8_t) {}
extern "C" void matter_share_start(core::Bus*) {}
extern "C" void matter_share_request(std::uint16_t, std::uint32_t) {}
extern "C" int matter_open_commissioning_window(std::uint16_t) { return -1; }
extern "C" bool matter_read_onboarding(char*, std::size_t, char*, std::size_t) { return false; }

#endif
