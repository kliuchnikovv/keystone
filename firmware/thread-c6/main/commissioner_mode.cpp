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

// The CHIP stack itself: the commissioner brings it up by hand (see mode_start),
// because esp_matter::start() would also start a Thread stack of its own.
#include <lib/support/CHIPMem.h>
#include <lib/dnssd/Resolver.h>
#include <platform/CHIPDeviceLayer.h>
#include <platform/PlatformManager.h>

#include "commissioner.hpp"
#include "hubproto/version.hpp"
#include "image_slots.hpp"
#include "matter_paa.hpp"
#include "pending_commission.hpp"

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
//
// The boot_id matters: the core uses it as its resync primitive — a frame
// whose boot_id differs from the chip's registered one clears that chip's
// entities. The reports here must carry the SAME id as the pseudo-chip's
// HELLO and DECLAREs (commissioner::kBootId), or the core would wipe the
// entities the moment the device was added, and the device would vanish from
// the app right after it appeared.
hubproto::Header matter_header(hubproto::MsgType type, std::uint16_t entity, std::uint16_t seq) {
  hubproto::Header h{};
  h.version = hubproto::kProtocolVersion;
  h.type = type;
  h.chip_id = commissioner::kChipId;
  h.boot_id = commissioner::kBootId;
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
                          std::uint32_t timeout_ms) {
  otInstance* ot = esp_openthread_get_instance();
  if (ot == nullptr) {
    ESP_LOGW(kTag, "no OpenThread instance: the device would refuse the network");
    return false;
  }
  // The dataset is not there the moment the chip boots: the Thread role is
  // enabled by a separate task (thread_network_task), which restores the
  // dataset from NVS and only then makes it active. Reading it too early
  // gives an empty answer, and an empty dataset is worse than none — the
  // device accepts the commissioning and then refuses the network at the
  // ThreadNetworkSetup step, and the person is left with "the device did not
  // answer" for a device that answered perfectly well.
  //
  // So wait for it: the caller gives us a deadline (the dataset the device
  // needs is worth a few seconds), and we poll until the dataset appears.
  const std::uint32_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
  for (;;) {
    static otOperationalDatasetTlvs tlvs{};
    esp_openthread_lock_acquire(portMAX_DELAY);
    const otError err = otDatasetGetActiveTlvs(ot, &tlvs);
    esp_openthread_lock_release();
    if (err == OT_ERROR_NONE && tlvs.mLength > 0) {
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
    if (xTaskGetTickCount() >= deadline) {
      ESP_LOGW(kTag, "no active Thread dataset after %u ms (err %d)", static_cast<unsigned>(timeout_ms),
               static_cast<int>(err));
      return false;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// Set when the attempt is over (the device was added, or it failed, or the
// user/safety-net asked to stop).
volatile bool g_attempt_over = false;

// Last time we had a reason to stay in the commissioner image — set at boot
// and refreshed by every mode_commission() call. Milliseconds since boot
// (xTaskGetTickCount * portTICK_PERIOD_MS). The watchdog in home_task uses it
// to send us home when nobody has asked for anything in a long time — a user
// who opened "Find devices" and walked away must not leave the hub without
// its bridge forever.
volatile std::uint32_t g_last_activity_ms = 0;

// How long to wait before going back to the server image: the final report
// has to reach the brain, and the brain has to pass it on to the app.
constexpr std::uint32_t kHomeDelayMs = 8000;

// Safety-net timeout: when nothing has happened for this long, come home. 5
// minutes matches the default commissioning window Matter uses in
// OpenCommissioningWindow, which is how long a device stays joinable.
constexpr std::uint32_t kIdleWatchdogMs = 5 * 60 * 1000;

// The task that brings the server image back. It cannot run in the progress
// callback: that one runs on CHIP's own task, and blocking it would stall the
// stack.
void home_task(void* /*arg*/) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(500));
    if (!g_attempt_over) {
      // Watchdog: if nothing has happened for kIdleWatchdogMs, stop waiting.
      // A user who opened "Find devices" and left without adding anything
      // would otherwise leave the bridge missing from Apple Home forever.
      const std::uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
      if (g_last_activity_ms != 0 && now - g_last_activity_ms >= kIdleWatchdogMs) {
        ESP_LOGI(kTag, "nothing has asked us to commission for %u s — going home",
                 static_cast<unsigned>(kIdleWatchdogMs / 1000));
        g_attempt_over = true;
      }
      continue;
    }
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

// Tell the brain that the attempt is over and why. The brain owns the
// app-visible status, so a refusal that only reaches the log leaves the app
// waiting for a timeout that says nothing about what went wrong.
//
// The attempt is over as well: the home_task must take the chip back to the
// server image, or the hub stays without its bridge (and without Apple Home)
// until the idle watchdog fires — five minutes for a request that was refused
// in a millisecond.
void report_refusal(hubproto::MatterCode code) {
  if (g_bus != nullptr) {
    hubproto::MatterResult res{};
    res.state = hubproto::MatterState::Failed;
    res.code = code;
    res.entity_id = 0;
    std::uint8_t buf[16];
    const auto r = hubproto::encode_matter_result(res, buf, sizeof(buf));
    if (!r.ok) {
      ESP_LOGE(kTag, "the failure report does not fit a frame");
    } else {
      g_bus->publish(matter_header(hubproto::MsgType::MatterResult, 0, 0), buf, r.len);
    }
  }
  g_attempt_over = true;
}

}  // namespace

namespace commissioner {

// Bring the CHIP controller up and start the worker. Called from the
// co-processor's main, after the Thread network is up (the dataset comes from
// it).
bool mode_start(core::Bus* bus) {
  g_bus = bus;
  // Prime the idle-watchdog clock before the home_task even starts — if
  // start() or setup_commissioner() hangs, a zero g_last_activity_ms kept the
  // watchdog silent (the check reads it as "no activity to measure yet").
  g_last_activity_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
  if (!start(bus, commissioner_sink, commissioner_dataset, commissioner_progress)) {
    ESP_LOGE(kTag, "the commissioner's worker did not start");
    report_refusal(hubproto::MatterCode::Unsupported);
    return false;
  }
  if (xTaskCreate(home_task, "cmsr_home", 3072, nullptr, 3, nullptr) != pdPASS) {
    ESP_LOGE(kTag, "could not create the task that brings the server image back");
  }

  // The CHIP stack and its event loop have to be up BEFORE the controller is
  // initialised.
  //
  // esp-matter's own `esp_matter::start()` does exactly this, but it also
  // brings up a Thread stack of its own (`init_thread_stack_and_start_thread_task`),
  // and this image runs its own OpenThread — the one whose dataset it hands
  // to the device. Two Thread stacks on one chip is not a thing, so the
  // three calls it makes are done here instead, minus the Thread one.
  //
  // Without them nothing else works, and nothing says so: the controller
  // comes up (the fabric, the NOC, the CASE server — all fine), but the
  // event loop that `ScheduleWork()` posts to is not running, so the work
  // that initialises the BLE layer never happens. The commissioning then
  // starts, scans for the device, and finds nothing — silently, with no
  // error anywhere.
  //
  // These three calls are OUTSIDE the CHIP stack lock on purpose: the lock
  // itself is part of the stack that is not up yet, and taking it here ends
  // in "Chip stack locking error" and an abort() — the stack cannot lock
  // itself before it exists.
  if (chip::Platform::MemoryInit() != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "the CHIP memory pool did not come up");
    report_refusal(hubproto::MatterCode::Unsupported);
    return false;
  }
  if (chip::DeviceLayer::PlatformMgr().InitChipStack() != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "the CHIP stack did not come up");
    report_refusal(hubproto::MatterCode::Unsupported);
    return false;
  }
  if (chip::DeviceLayer::PlatformMgr().StartEventLoopTask() != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "the CHIP event loop did not start");
    report_refusal(hubproto::MatterCode::Unsupported);
    return false;
  }
  ESP_LOGI(kTag, "the CHIP stack and its event loop are up");

  {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    auto& client = esp_matter::controller::matter_controller_client::get_instance();
    esp_err_t err = client.init(kNodeId, kFabricId, kUdpPort);
    if (err != ESP_OK) {
      ESP_LOGE(kTag, "the CHIP controller did not come up: %s", esp_err_to_name(err));
      report_refusal(hubproto::MatterCode::Unsupported);
      return false;
    }
    // The PAA trust store has to be in place before setup_commissioner():
    // that is where esp-matter reads it.
    matter_install_paa_trust_store();
    err = client.setup_commissioner();
    if (err != ESP_OK) {
      ESP_LOGE(kTag, "setup_commissioner failed: %s", esp_err_to_name(err));
      report_refusal(hubproto::MatterCode::Unsupported);
      return false;
    }
    controller_ready();
  }
  ESP_LOGI(kTag, "the Matter commissioner is up (node %llu, fabric %llu)",
           static_cast<unsigned long long>(kNodeId), static_cast<unsigned long long>(kFabricId));
  // Drain anything the server image queued for us before the swap. That is
  // the whole point of the swap: the app wants us to commission THIS payload,
  // not to wait for a fresh MatterPair that nobody will send. The watchdog
  // clock is refreshed below so the home_task does not come home while the
  // first attempt is still running.
  //
  // The payload is consumed only if the attempt really starts. Otherwise it
  // stays in NVS, and the next boot (or the next attempt) can still use it —
  // the bytes the phone read from the QR code exist nowhere else.
  {
    std::uint8_t kind = 0;
    std::uint8_t bytes[80];
    std::size_t len = 0;
    if (pending_commission::take(kind, bytes, sizeof(bytes), len)) {
      ESP_LOGI(kTag, "picked up a queued payload (kind %u, %u bytes) — commissioning now",
               static_cast<unsigned>(kind), static_cast<unsigned>(len));
      mode_commission(kind, bytes, len);
      // mode_commission() reports the refusal to the brain; here we only need
      // to know whether the payload may be forgotten.
      if (commissioner::attempt_running()) {
        pending_commission::clear();
      } else {
        ESP_LOGW(kTag, "the queued payload stays in NVS: the attempt did not start");
      }
    } else {
      // Nothing was queued: this is a plain boot into the commissioner image
      // (a manual swap, or the chip came back here on its own). The nodes the
      // hub commissioned earlier are in NVS and have to be declared again —
      // otherwise the core, which clears a chip's entities on every
      // declaration cycle, has nothing to show and the devices vanish from
      // the app.
      //
      // The restore reads their descriptors over CASE, so it needs the Thread
      // network — which comes up a moment after the boot. The worker retries
      // the read on the next cycle, so a device that is asleep is simply
      // declared from its last known entity list.
      ESP_LOGI(kTag, "no queued payload: restoring the Matter nodes the hub knows");
      commissioner::restore();
    }
  }
  return true;
}

// Start the mDNS resolver — the thing that finds a device's operational
// address.
//
// CHIP has two ways to initialise it, and only one of them is ours: the
// Matter *server* does it in src/app/server/Server.cpp ("Resolver::Init(
// DeviceLayer::UDPEndPointManager())"), and this image has no Matter server —
// it is a commissioner. So the minimal mDNS server was never started, it had
// no listening UDP endpoint, and the query went nowhere: the commissioning
// died at "FindOperationalForStayActive" with CHIP_ERROR_NO_ENDPOINT (0x46) —
// "the broadcast had no endpoint to go out of".
//
// Doing it by hand is what makes the query go out over the *Thread* transport
// (the connectivity manager's endpoint manager is the Thread one here), into
// the mesh — where our own SRP/DNS-SD server answers it.
//
// It must be called **after** the Thread role is up: the resolver binds its
// listening endpoint on the "ot" netif, and a netif without an IPv6 address
// cannot send the query out (the same 0x46, from the other end).
//
// And it must be called **from a task of its own**, not from the OpenThread
// callback: it creates a UDP endpoint, which goes through lwIP and waits for
// the OpenThread task-switching lock — the callback holds that lock, so the
// two wait for each other and the chip freezes.
//
// Returns false when the resolver could not be started.
bool mode_start_mdns_resolver() {
  // The resolver lives in the CHIP stack, so the stack has to be up: the
  // controller comes up in mode_start(), which runs in parallel with the
  // Thread bring-up that calls us.
  for (int waited = 0; waited < 100 && !ready(); ++waited) {
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  if (!ready()) {
    ESP_LOGE(kTag, "the CHIP controller is not up yet: the mDNS resolver cannot be started");
    return false;
  }
  // The CHIP stack lock — the resolver creates a UDP endpoint, and CHIP's
  // endpoint pool asserts that the stack is locked *by this thread*
  // ("assertChipStackLockedByCurrentThread()" in src/inet/InetLayer.h).
  // Without the lock the chip aborts.
  esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
  const CHIP_ERROR err =
      chip::Dnssd::Resolver::Instance().Init(chip::DeviceLayer::UDPEndPointManager());
  if (err != CHIP_NO_ERROR) {
    ESP_LOGE(kTag, "the mDNS resolver did not come up: %s", chip::ErrorStr(err));
    return false;
  }
  ESP_LOGI(kTag, "the mDNS resolver is up (the commissioner's queries go out over Thread)");
  return true;
}

// The brain asked us to commission a device (MatterPair).
void mode_commission(std::uint8_t kind, const std::uint8_t* bytes, std::size_t len) {
  // Push the idle watchdog back: this was a real request, we are not idle.
  g_last_activity_ms = xTaskGetTickCount() * portTICK_PERIOD_MS;
  const Start s = commission_payload(kind, bytes, len);
  // A refusal has to reach the brain, not only the log. The brain owns the
  // app-visible status, and the app is sitting on "Looking for the device…"
  // with a deadline of three minutes: without a report it waits for a timeout
  // that says nothing about what actually went wrong (and a stale attempt
  // would keep the next one from starting at all).
  hubproto::MatterCode code = hubproto::MatterCode::Ok;
  bool refuse = false;
  switch (s) {
    case Start::kStarted:
      ESP_LOGI(kTag, "the commissioning started (kind %u, %u bytes)", static_cast<unsigned>(kind),
               static_cast<unsigned>(len));
      break;
    case Start::kNotReady:
      ESP_LOGW(kTag, "the commissioner is not up yet");
      code = hubproto::MatterCode::Unsupported;
      refuse = true;
      break;
    case Start::kBusy:
      ESP_LOGW(kTag, "another attempt is running");
      code = hubproto::MatterCode::Busy;
      refuse = true;
      break;
    case Start::kNoSetupHash:
      ESP_LOGW(kTag, "the payload carries no setup passcode (kind %u) — only a QR code can start PASE",
               static_cast<unsigned>(kind));
      code = hubproto::MatterCode::NoSetupHash;
      refuse = true;
      break;
    case Start::kBadPayload:
      ESP_LOGW(kTag, "the payload is not a setup payload we can read");
      code = hubproto::MatterCode::BadPayload;
      refuse = true;
      break;
  }
  if (!refuse) return;
  // Tell the brain through the same channel the progress reports use.
  report_refusal(code);
}

// The app (or the hub) asked to stop whatever is running: drop the CHIP
// attempt (if any) and force the home_task to return to the server image.
// The brain is the one that owns the app-visible status (g_matter) — it
// resets that to Idle on its side when it sends the cancel to us, so we
// have no reason to push a progress frame back.
void mode_cancel() {
  ESP_LOGI(kTag, "matter cancel: giving the attempt up and going home");
  cancel();
  g_attempt_over = true;
}

// Back to the server image.
void mode_go_home() { image_slots::go_home(); }

}  // namespace commissioner
