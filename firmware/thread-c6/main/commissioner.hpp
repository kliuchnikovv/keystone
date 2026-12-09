// The Matter commissioner — the "B" side of the co-processor's image swap.
//
// The hub does not carry Matter any more: brain-s3 has no CHIP stack, no radio
// and no commissioner (that was what ate the DRAM the plugin runtime needs).
// Instead this co-processor carries a second image — this one — which it boots
// into when a Matter device has to be added, does the commissioning, and then
// switches back to the server image.
//
// What this file is: the CHIP controller side, ported from the brain's
// matter_bridge (which is where it lived while the brain still carried
// Matter). A commissioned node is not a "chip" with a UART of its own: it is a
// pseudo-chip (0x03) whose messages this file produces and sends to the brain
// over the UART — the same DECLARE/STATE/COMMAND/CMD_ACK the hub's core sees
// from the real co-processors, which is what keeps the core radio-free and
// untangled from CHIP.
//
// The Thread dataset the device needs comes from this chip's own OpenThread
// instance — the same network the co-processor lends to the hub — so the
// commissioner never has to ask anybody for it.
//
// Threads: CHIP calls back on its own task (commissioning result, attribute
// reports). A single worker task owns every CHIP call (pair, read Descriptor,
// subscribe, invoke) and every publish to the brain. Callbacks only enqueue;
// nothing touches the entity table from two tasks at once.
//
// This header deliberately has no CHIP includes: main.cpp can use it without
// dragging the Matter SDK into its own translation unit.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/uart_transport.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"

namespace commissioner {

// The pseudo-chip id of "the Matter nodes the brain itself commissioned". 0x01 and 0x02
// are the two UART co-processors; a commissioned node lands here, so every entity keeps
// one owner and the core's routing needs no special case.
//
// It comes from the shared protocol layer: the brain routes the commissioning to
// the pseudo-chip and accepts its progress reports from exactly that id. A
// report under any other id is dropped without a word, and the app is left
// waiting for a timeout that says nothing.
inline constexpr std::uint8_t kChipId = hubproto::kChipIdMatter;

// The pseudo-chip's boot id.
//
// It is a constant, and it must stay one across every frame the pseudo-chip
// sends — including the MatterResult reports. The core uses the boot_id as
// its resync primitive (core/radio_coordinator.hpp): a frame whose boot_id
// differs from the one the chip was registered with clears the chip's
// entities and asks it to declare again.
//
// So a report that says "boot 0" next to a HELLO that says "boot 1" makes the
// core wipe the entities that were just declared — right after the device
// was added, the device would vanish from the app.
inline constexpr std::uint8_t kBootId = hubproto::kMatterBootId;

// First entity id of the Matter pseudo-chip (0x0300..), mirroring the Zigbee chip's
// 0x0100 range. Four entities per node, four nodes: enough for a home's Matter devices
// and small enough to keep the persisted table tiny.
inline constexpr std::uint16_t kFirstEntityId = 0x0300;

// Deliver a message into the hub bus as if chip 0x03 had sent it (DECLARE, STATE,
// CMD_ACK). main.cpp points this at ChipRouter's inbound injection.
using Sink = void (*)(void* ctx, const hubproto::Header& h, const std::uint8_t* payload,
                      std::size_t len);

// The same frames, but on their way to the co-processor that carries the hub's
// Matter bridge (chip 0x02): the Matter devices the hub controls belong
// inside the hub, next to the Zigbee ones, so a controller sees one device
// with everything in it.
//
// The mirror must not pass through the hub core: the registry overwrites the
// owner of an entity on every DECLARE, so a mirrored DECLARE would take the
// entity away from the Matter pseudo-chip. main.cpp points this at
// ChipRouter's publish(), which goes straight into the co-processor's UART.
using Mirror = void (*)(void* ctx, const hubproto::Header& h, const std::uint8_t* payload,
                       std::size_t len);

// Borrow the Thread network's operational dataset from the co-processor that has the
// radio (chip 0x02). Called on the worker task, which may block for `timeout_ms`.
using DatasetFn = bool (*)(void* ctx, std::uint8_t* out, std::size_t cap, std::size_t& len,
                           std::uint32_t timeout_ms);

// How the attempt reported by `matter.commission` is going. main.cpp turns these into the
// app's `matter` push and `matter.status`.
using ProgressFn = void (*)(void* ctx, hubproto::MatterState state, hubproto::MatterCode code,
                            std::uint16_t entity);

// Create the worker queue/task. Called early, while the internal heap is one block.
bool start(void* ctx, Sink sink, DatasetFn dataset, ProgressFn progress);

// Where the mirror of the Matter frames goes (see Mirror above). Set it after
// start(); until then the Matter devices are not wrapped by the hub's bridge.
void set_mirror(void* ctx, Mirror mirror);

// ---- the mode's glue with the co-processor -------------------------------------

// Bring the CHIP controller up and start the worker. `bus` is the co-processor's
// bus to the brain: the commissioner publishes into it as chip 0x03.
bool mode_start(core::Bus* bus);

// The brain asked for a commissioning (MatterPair).
void mode_commission(std::uint8_t kind, const std::uint8_t* bytes, std::size_t len);

// The app (or the hub) asked to stop whatever is running: schedule the usual
// return to the server image. If an attempt is in flight, the CHIP controller
// is told to drop it; if the commissioner is just waiting (no attempt yet),
// the watchdog still brings the server image back after the home-delay.
void mode_cancel();

// Switch back to the server image and reboot.
void mode_go_home();

// Start the mDNS resolver — the thing that finds a device's operational
// address.
//
// The commissioner's image has no Matter server, and the Matter server is
// what normally starts CHIP's mDNS resolver (src/app/server/Server.cpp:
// "Resolver::Init(DeviceLayer::UDPEndPointManager())"). Without it the
// resolver has no listening UDP endpoint and the query for the device goes
// nowhere — the commissioning dies at "FindOperationalForStayActive" with
// CHIP_ERROR_NO_ENDPOINT.
//
// It has to be called after the Thread role is up: the resolver binds its
// endpoint on the "ot" netif, and a netif without an IPv6 address cannot
// send the query out.
//
// Returns false when the resolver could not be started.
bool mode_start_mdns_resolver();

// The CHIP controller/commissioner exists (set after setup_commissioner()).
void controller_ready();
bool ready();

// Is an attempt running (or queued)? The caller uses it to decide whether the
// queued payload may be forgotten: it is the only copy of the bytes the phone
// read from the device's QR code, and it must survive an attempt that did not
// start.
bool attempt_running();

// Re-read the descriptors of the nodes saved in NVS (called once, after the hub's own
// tables exist: the DECLARE/STATE messages need the registry and the app queue). A node
// whose descriptor cannot be read stays saved and is tried again on the next boot.
void restore();

// Re-send every DECLARE (and DECLARE_END) for the entities the bridge knows. The core asks
// for this with a QUERY when it (re)discovers the pseudo-chip, exactly as it does for a
// co-processor that rebooted.
void republish();

// How `commission_payload` went. Kept apart from a bool because the app must not be told
// "another attempt is running" when the real answer is "this payload carries no passcode":
// a QR code is the only payload that can start PASE.
enum class Start : std::uint8_t {
  kStarted,
  kNotReady,     // the commissioner is not up (yet)
  kBusy,         // an attempt is already queued or running
  kNoSetupHash,  // kind 0/1: carries the device's identity but not its setup passcode
  kBadPayload,   // kind 2, but the bytes are not a setup payload we can parse
};

// `matter.commission` from the app: the QR payload bytes (kind 2).
Start commission_payload(std::uint8_t kind, const std::uint8_t* bytes, std::size_t len);

// The console's explicit forms: a passcode + discriminator (the label's numbers), or a
// manual/QR payload string. `with_dataset` hands the co-processor's Thread network over.
bool commission_pin(std::uint64_t node_id, std::uint32_t pincode, std::uint16_t discriminator,
                    bool with_dataset);
bool commission_code(const char* code, bool with_dataset, std::uint64_t node_id);

// Abort an attempt that is still running (the BLE scan waits ~60 s).
void cancel();

// Open a fresh commissioning window on a device the hub already owns, so another
// administrator (Apple Home, Google Home, …) can join the same device. Enhanced
// Commissioning Method: the SDK generates a new passcode + salt and the callback
// below hands back the manual setup code the user types into the other app. The
// window stays open for `timeout_s` or until the other admin finishes.
enum class ShareResult : std::uint8_t {
  kStarted,         // the request was accepted; the manual code arrives via the handler
  kNotReady,        // the commissioner is not up yet
  kBusy,            // a commissioning or share is already running
  kUnknownEntity,   // no Matter entity with this id
};

// The handler the caller sets before `share()`. Fires once per share: `manual_code`
// is the 11-digit string to type into the other admin (or null on `error`).
using ShareFn = void (*)(void* ctx, std::uint16_t entity_id, const char* manual_code,
                         const char* error);
void set_share_handler(void* ctx, ShareFn fn);

ShareResult share(std::uint16_t entity_id, std::uint16_t timeout_s);

// A COMMAND from the hub core for an entity of chip 0x03. `payload` is the COMMAND body:
// entity_id(u16), attr_id(u8), value. Answers CMD_ACK for `seq` once CHIP accepted the
// invoke/write. Returns false when the entity/attribute is not a Matter binding (the
// dispatcher then reports Unreachable without pretending).
bool command(std::uint16_t seq, const std::uint8_t* payload, std::size_t len);

// Make a Matter device identify itself: the Identify command (the Matter way of
// blinking) on the endpoint that has the cluster. Returns false when the request
// could not be queued — the device may still not have one (the worker says so in
// the log).
bool identify(std::uint16_t entity_id, std::uint16_t seconds);

// Take a Matter device out of the hub's fabric (the app's Remove device).
//
// The worker publishes an UNDECLARE for every entity of the node (the core
// forgets them, the Thread co-processor drops the bridged endpoints) and forgets
// the node, then asks the commissioner to remove it from the fabric. The local
// cleanup is immediate and does not depend on the device answering: a device
// that is offline or factory reset must still leave the hub and Apple Home.
//
// `entities` receives the entity ids of the node (at most `capacity`), `count`
// how many there are — the caller cleans the hub's own memory of them (desired
// values, names, rooms). A node with more entities than `capacity` still leaves;
// the extras are simply not reported back.
enum class RemoveResult : std::uint8_t {
  kQueued,          // the worker will do it
  kNotReady,        // the commissioner is not up (yet)
  kBusy,            // a commissioning or share is in progress
  kUnknownEntity,   // no Matter entity with this id
};
RemoveResult unpair(std::uint16_t entity_id, std::uint16_t* entities, std::size_t capacity,
                    std::size_t& count);

// Does the device have the Identify cluster at all? The answer comes from the
// descriptor (the ServerList — Identify is a server cluster on the device that
// blinks), so the hub can tell the person "this device cannot blink" instead
// of pretending.
bool can_identify(std::uint16_t entity_id);

// A chip-meta COMMAND from the brain: the payload is
// {0, 0, attr(u8), arg_lo(u8), arg_hi(u8)} — the same shape the console and
// the app's "Remove device" use (see send_chip_meta() in the brain).
//
// attr is kMetaPair (0x01), kMetaUnpair (0x02) or kMetaIdentify (0x03); arg
// carries the entity id (for identify) or the number of seconds (for pair).
// The commissioner is the Matter side of the hub, so it is the one that takes
// a device out of the fabric — but only the commissioner image runs it, so
// the server image must say so instead of dropping the request silently.
//
// Returns false when the request cannot be served (not the commissioner image,
// the queue is full, or the op is not ours).
bool meta(std::uint8_t attr, std::uint16_t arg);

}  // namespace commissioner
