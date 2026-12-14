# Matter backlog — what a full Matter bridge needs

State today (`main`, commit `6ad8bd2`): `thread-c6` is a full Matter Bridge
(aggregator endpoint 0x000E + dynamic bridged endpoints via `app_bridge_*`,
persisted NVS). Apple Home commissioned it over BLE + Thread; every toggle in
Home flips the real IKEA plug end-to-end. Bridged endpoints carry On/Off
Light + EPM (ActivePower W) + EEM (CumulativeEnergyImported Wh) clusters when
declared. Build path: Docker image `espressif/esp-matter:release-v1.6_idf_v5.5.5`
(Route 3 below); flash from host esptool.

Removing a Zigbee device (`unpair`, console or app) removes its Matter mirror too: the brain remembers the
unpair request, and once the Zigbee chip has declared again without that entity it sends the Matter chip
`Undeclare` (hubproto 0x04, entity in the header); thread-c6 removes the bridged endpoint (and its NVS record)
under the Matter stack lock. Deliberately tied to the explicit request, not to "an entity is missing" — one lost
DECLARE frame must never delete an endpoint people have put in rooms and automations. Not covered: a device
that leaves by itself (factory reset) and an unpair pending across a brain reboot.

Removing a **Matter** device (one the hub's own commissioner holds) is a separate path: the bridge undeclares
the device's entities and asks the commissioner to remove the node from the fabric — see "Removing a Matter
device" below.

## Device types on the bridge

Every hub entity becomes at least one bridged endpoint; `core/matter_plan.hpp` (host-tested) picks
the Matter device type from its attributes and the extra clusters to add, and the choice rides in
the endpoint's persisted "device type id" (low 16 bits the Matter device type, above them the
extras), so a restored endpoint has exactly the clusters it was created with. A combined
temperature/humidity sensor is the exception: it becomes two endpoints (see below).

| hub entity | Matter device type | extra clusters |
|------------|--------------------|----------------|
| plug / on-off only | On/Off Plug-in Unit | Electrical Power / Energy Measurement |
| brightness | Dimmable Light | power, energy |
| + colour temperature / + xy | Color-Temperature / Extended Color Light | power, energy |
| temperature, illuminance | Temperature / Light Sensor (first one present) | the other reading, Power Source |
| humidity with another reading | an extra **Humidity Sensor (0x0307)** endpoint | Power Source stays on the main endpoint |
| occupancy | Occupancy Sensor (PIR) | temperature, illuminance, Power Source |
| contact | Contact Sensor | temperature, Power Source |
| thermostat (setpoint, mode) | Thermostat (heating) | Power Source |
| button | Generic Switch (momentary, release, long press) | Power Source |

Power Source rides along with **every** entity that has a battery attribute — the hub knows the
level, so the endpoint gets the cluster that reports it, whatever the device is.

**Humidity is its own endpoint.** A controller builds an accessory from the endpoint's *device
type*, not from every cluster on it: Apple Home does not render a `RelativeHumidityMeasurement`
(0x0405) cluster that rides along on a Temperature Sensor (0x0302) or an Occupancy Sensor (0x0107).
`plans_for()` therefore returns two plans when an entity reports humidity *and* has another primary
type: the main one unchanged, plus a `Humidity Sensor` (0x0307) on channel 1. The main endpoint keeps
the old `UniqueID` (`3:0300`) so Apple Home keeps the room and the automations; the extra one gets
`:h` (`3:0300:h`) and its `NodeLabel` gets `" humidity"`. Battery and the other extras stay on the
main endpoint. A humidity-only sensor remains a single endpoint. Both endpoints are persisted:
`BridgedAddr` stores the channel after `chip_id`/`entity_id`, old 4-byte NVS records restore as
channel 0, and `stored_matches()` ignores the legacy `kXHumidity` extra so the existing sensor is
not re-created (which would change its `UniqueID`). `apply_state()` routes humidity to channel 1
and everything else to channel 0; UNDECLARE removes both. Quick check after flashing:
`inject set 0x0300 humidity 601` must print `STATE -> Matter ep=<humidity endpoint> Humidity=6010`,
and `python3 scripts/kcon.py -p /dev/ttyACM2 --watch` must show that endpoint as channel 1 with
`kind 0x0307` in the bridge table. Verified on hardware 17.11.2026: after flashing the bridge
printed `endpoint 8 -> device entity 0x0300 channel 1` (`3:0300:h`, `humidity`), and the inject
above printed `STATE -> Matter ep=8 Humidity=6010`. Only Apple Home's own display is unverified.

The two directions of the mapping, and where each one lives:

- **hub → Matter** (`core/matter_plan.hpp`): the hub attribute `battery` becomes the Power Source
  cluster (0x002F) on the bridged endpoint, with the BAT feature and `BatPercentRemaining` in
  half-percent.
- **Matter → hub** (`core/matter_entity.hpp`, the brain's commissioner): the Power Source cluster
  becomes the hub attribute `battery` — but only when the cluster says it is a *battery*.

Things learnt the hard way (all found by `inject`, the brain console tool that declares a made-up device to
the Matter chip only: `inject dimmer|ctlight|colorlight|sensor|motion|contact|thermostat|button`, `inject set
<entity> <attr> <value>`, `inject clear`):

- `app_bridge_create_new_device`'s last argument is the device's *private data*, not an out-parameter.
- The occupancy cluster aborts the chip unless a sensing feature (PIR) is set.
- BooleanState and OccupancySensing are code-driven clusters: `attribute::update` is refused, the cluster
  object (`registry().Get(path)`, then `SetStateValue` / `SetOccupancy`) has to be told. Relative
  Humidity is code-driven in the same way — and invisible to Apple Home unless the endpoint's device
  type is 0x0307, hence the separate endpoint above.
- Switching a lamp on makes the Matter stack move CurrentLevel to 1 by itself, and it initialises attributes
  while an endpoint is created or restored. The bridge ignores level/colour/thermostat writes during endpoint
  construction, for 8 s after boot and for 0.6 s after mirroring an "on", otherwise the real lamp would be
  dimmed to 1 by its own mirror.
- The cluster set of an endpoint cannot change after creation, so an entity whose attributes changed (a lamp
  whose colour modes were read) gets a new endpoint; a bare legacy on/off-light id counts as matching so the
  plug keeps its accessory (and, as before, its power/energy clusters are absent after a restore).
- Clusters must be enabled in `sdkconfig.defaults` (`CONFIG_SUPPORT_THERMOSTAT_CLUSTER`, `..._SWITCH_...`,
  `..._OCCUPANCY_SENSING_...`, `..._POWER_SOURCE_...`) or the link fails. 20 bridged devices fit
  (`CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT=22`).
- A controller dragging a slider produces many writes: level, colour and thermostat commands are debounced
  (150 ms, latest wins) before they go to the brain; on/off is immediate.
- **The Power Source cluster has no `Source` attribute** in the current Matter revision (0.9-fall2025,
  the one esp-matter 1.6 ships): the old mandatory `Source` = 4 (Battery) is gone. What says "battery"
  is the cluster's **feature map** (attribute 0xFFFD) — bit 1 is BAT, bit 0 is WIRED. The same cluster
  with the WIRED bit describes a mains supply, so "the endpoint has a Power Source cluster" is not
  enough to call it a battery: the feature map has to be read (a second read, per endpoint, after the
  Descriptor has said which endpoints have the cluster at all).
- The bridged endpoints carry the **Bridged Node** device type (0x0013) next to their real one
  (`esp_matter_bridge` adds it), and that is the type that makes the Power Source cluster legal on
  the endpoint — it is mandatory there, not on the Dimmable Light or the Plug-in Unit.

Not verified: any of this against a real Zigbee device of that type, and with a controller (Apple Home) —
only with the injected devices and the plug.

## Rooms in Apple Home: why everything lands in "Default Room"

**Symptom:** every device the hub exposes to Apple Home shows up in the *Default Room* instead of
the room the user put it in.

**First, what is not the cause.** Matter does not carry rooms, and a bridge cannot assign one.
Apple's own HomeKit documentation says so for a bridge (`HMAccessory.isBridged`):

> When you add a bridge to a room, the accessories behind the bridge are not automatically added to
> the room because the bridge and its accessories might be located in different rooms. Manage each
> accessory's room independently.

A Matter bridge in production says the same (nomos Controller docs):

> Assign the devices to your rooms in the app, because Matter does not transfer rooms.

So "the hub cannot set the room" is by design. The room is the user's business, made once in the
Home app. The defect is different, and it is ours: **Apple Home does not recognise our devices
again after the bridge restarts, so it treats them as new and puts them back into the Default
Room.** From the Homey Matter Bridge issue (athombv/com.athom.matter-bridge#11), describing
exactly this behaviour:

> iOS connects to the bridge; the bridge presents a list of devices. If that list doesn't contain
> all the devices that you have previously assigned to a room, those devices are basically deleted.
> When the bridge eventually presents such devices, iOS thinks they are new and assigns them to
> the Default Room.

### What the bridge tells the controller about a device

Every bridged endpoint carries the **Bridged Device Basic Information** cluster (0x0039), and that
is where the controller reads the device's name and identity. What we fill in today (checked in
`firmware/thread-c6/main/matter_bridge.cpp` — it never touches the cluster):

| attribute | id | what it is for | our state |
|-----------|-----|----------------|-----------|
| `NodeLabel` | 0x0005 | the name the user sees; writable | **absent** — esp-matter's `create()` does not create it |
| `UniqueID` | 0x0012 | tells the controller this is the same device after a restart | **absent** — needs `CHIP_CONFIG_USE_ENDPOINT_UNIQUE_ID=1`, ours is `0` |
| `ProductName` | 0x0003 | what the device is called in the bridge's device list | absent |
| `VendorName` | 0x0001 | the vendor | absent |
| `Reachable` | 0x0011 | online/offline | present (esp-matter default) |

Without `UniqueID` the controller has nothing stable to match against: our bridged endpoints keep
their endpoint ids across reboots (they are restored from NVS), but the *accessory record* in the
Home app has nothing to tie to, so it is recreated — in the Default Room, without the old name and
without the old automations.

### Three levels of fix, cheapest first

**Level 1 — identity and name (the real fix).** Fill the Bridged Device Basic Information
cluster on every bridged endpoint:

- `NodeLabel` = the device's name in the hub's registry (`entity_names` already holds it, and the
  app can rename it), so Apple Home shows a name instead of a generic one;
- `UniqueID` = a stable string derived from the hub identity of the entity (`chip_id` +
  `entity_id`), which is what lets the controller recognise the device after a restart and keep
  its room;
- `ProductName` / `VendorName` — so the bridge's device list is readable.

Needs `CHIP_CONFIG_USE_ENDPOINT_UNIQUE_ID=1` in the build (esp-matter creates the attribute only
then) and a mirror of `NodeLabel` back into the hub, so a rename in Apple Home becomes a `name.set`
in the hub.

**Level 2 — no half-populated bridge.** The endpoints are created *when a DECLARE arrives*
(`ensure_bridged_endpoint`), which is after the bridge is up and possibly after the controller has
already subscribed. A controller that sees a device appear later treats it as new. Two ways out:
create every endpoint before the bridge hands itself to the controller, or hold the subscription
until the entity list is complete. The Homey fix was exactly this: delay the bridge until every
app is up.

*Looked at the source; there is no such window.* The DNS-SD server — the thing that makes the
bridge visible to a controller on the network — is started by CHIP's own event handler
(`device_callback_internal` → `DnssdServer::Instance().StartServer()`), and that handler is
registered inside `chip_init()`, which runs inside `esp_matter::start()`. **CHIP cannot see the
address event before that**, so the bridge is not findable on the network before the Matter stack
is up. The restore of the endpoints from NVS (`app_bridge_initialize`) happens right after
`esp_matter::start()`, in `matter_bridge::start()` — before the bridge answers the brain or a
controller. So a controller that connects finds the full list of the devices of the previous run.

What *is* left is the devices the hub gained since the last run: they arrive with the brain's
mirrored DECLAREs, later. That is the normal way a bridge grows, and the controller is told about
them (esp-matter reports the change of the aggregator's PartsList). It is not the Homey failure:
that one is about devices the bridge *had* and did not show.

**Level 3 — actually assigning a room (research, probably a dead end).** The Bridged Device Basic
Information cluster has a writable attribute `DeviceLocation` (0x0017, `LocationDescriptorStruct`
with `LocationName`, `FloorNumber`, `AreaType`), added in Matter 1.6. It looks like the mechanism
for a room. But:

- esp-matter 1.6 (Matter 1.3/1.4 data model) does not generate it — it would need a hand-written
  attribute, or a newer stack;
- its access is `write: administer`, i.e. the *controller* writes it, not the bridge;
- it is unverified whether Apple Home reads it for a bridged device at all.

*Looked at what the controllers actually do — the attribute is not the mechanism.* The Matter Hub
of Home Assistant (the most used Matter bridge out there) says so in its own FAQ: "You need to
assign rooms manually in each controller app during or after pairing. The FixedLabel data is kept
in the bridge for future controller support." Google Home asks for the room itself while setting
the device up. Nothing writes `DeviceLocation` on a bridged device, because the room belongs to
the ecosystem, not to Matter.

The same source has the answer to our own problem, in one sentence:

> Alexa reacts to the smaller bridge by re-importing every device and dropping room and group
> assignments; **Apple Home is unaffected because it keys on the stable device id**.

Apple Home matches a device by its **stable id** — which is exactly the `UniqueID` this bridge
now publishes (level 1). So the fix was not a room attribute: it was to give the controller
something stable to match the device against. Level 3 stays undone on purpose.

**Verified on the hardware (the bridge side):** `UniqueID` is created and holds the stable id
(`1:0100`, `3:0300`), `NodeLabel` carries the hub's name for the device ("office Table"),
`ProductName` says what the device is ("plug-in unit", "temperature sensor"). The hub re-declares
the registry every time the co-processor reboots (the name lives in the hub, the co-processor
restores only the endpoints from NVS) — otherwise the name would be lost on every restart.

**The room survives a restart of the bridge — verified with a phone.** The device was moved out
of the Default Room in Apple Home, the co-processor was rebooted, and the device stayed in its
room. That confirms the diagnosis on a live controller: Apple Home matches a bridged device by
the stable device id, and now the bridge has one.

The research above is from Apple's HomeKit docs, the Matter spec, and the reported behaviour of
other Matter bridges; the "Apple Home puts unrecognised devices in the Default Room" mechanism is
documented by Homey — and the fix was checked on a live controller, as described above.

Matter is a stack of independent pieces. Each has its own effort and its own
failure mode; put together they let Apple Home / Google Home / Alexa see the
home's devices as first-class Matter accessories.

## The big pieces, bottom-up

### 1. OpenThread on chip 0x02 (Thread border router)

Bring up the Thread stack on the second C6:

- Managed component `espressif/esp-openthread` + `esp-thread-br` (BR
  = border router; the flavor that also does IPv6 routing to the LAN).
- sdkconfig: enable `CONFIG_OPENTHREAD_ENABLED`, pick a role
  (`CONFIG_OPENTHREAD_BORDER_ROUTER`), enable radio native (`OPENTHREAD_RADIO_NATIVE`).
- Dataset (network key, PAN ID, channel, xPAN). Persisted in `ot_storage`
  (already reserved in `partitions.csv`).
- Backbone network: how does Thread reach the LAN? Options:
  - Bring WiFi up on **the brain** (S3) and let the C6 border-route through
    it — needs a small routing bridge on the S3 side too (BR over UART).
    Extra work; keeps the C6 backbone-agnostic.
  - Or plug the C6 into WiFi itself — simpler code, but now the C6 juggles
    Thread + WiFi + Matter, tight on RAM.
- Verification: `ot cli` over the UART, form a network, see the border
  agent announced on the LAN via mDNS (`_meshcop._udp`).

Estimate: **1 focused session** just for this, longer if the backbone routing
choice above turns out fiddly.

### 2. esp-matter SDK integration

Matter itself. Add `espressif/esp-matter` as a component (large — many MB).
Depends on: OpenThread (above), the CHIP subtree, mbedTLS, and its own
partition layout (factory + KVS namespaces for fabrics, ACLs, groups,
attribute persistence).

- Partition rework: add `matter_kv` + `factory` (DAC/PAI live here) to the
  C6#2 table.
- App main gains `esp_matter::start()` and a data-model registration step.

Estimate: **1 session** for the plumbing, before any endpoint exists.

### 3. BLE for commissioning

Matter's first-time pairing runs over BLE (a Matter Commissioner talks to
the accessory over BLE, sets the fabric certificates, then Thread takes
over). The C6 has BLE, but running BLE + 802.15.4 + Matter on one chip
tightens memory. Coexistence config in sdkconfig.

If BLE gets crowded, alternate: **the brain S3 hosts SoftAP-based
commissioning** and hands the fabric off to the C6. More code, but leaves
the C6 free.

**What esp-matter can actually do on the C6** (read in the sources of
`release/v1.6` on 01.11.2026 — no hardware needed). The controller component
builds for the C6 (no SoC restriction in its `CMakeLists.txt`), and the C6
does have a Bluetooth LE radio (`SOC_BLE_SUPPORTED` in
`components/soc/esp32c6/include/soc/soc_caps.h`). But the *commissioning
transports* are not the same on every chip:

| command | what it needs | where esp-matter offers it |
|---|---|---|
| `pairing_ble_wifi`, `pairing_ble_thread` | the BLE transport, behind `CONFIG_ENABLE_ESP32_BLE_CONTROLLER` | **ESP32-S3 only** — the vendor docs say exactly that for both BLE pairing methods |
| `pairing_on_network` | the device is already on the same IP network, plus the setup PIN | any chip |
| `pairing_code` | a Matter pairing payload (the onboarding payload, or the manual code) | any chip |

So the Matter chip cannot run the BLE handshake the phone imagines. Two ways
out, and the app protocol already carries both:

- **payload pairing** (`pairing_code`): the phone hands over the payload it
  read from the air (our `kind 1`) or from the QR (`kind 2`), and the chip
  pairs with it. The device has to be reachable — on the home Wi-Fi, or over
  SoftAP.
- **on-network pairing**: the device is already on the home Wi-Fi, the phone
  sends the PIN and the discriminator (both of which it can read: the
  discriminator from the BLE advertisement, the PIN from the label or the QR),
  and the chip finds the device by mDNS.

The phone's Bluetooth read therefore stays useful — it *identifies* the
device and carries the payload — but it is not the transport of the
commissioning itself. The app must not tell the person that the phone does
the pairing.

**What the chip side will have to do with each kind** (the wire form is
already in place — `hubproto::MsgType::MatterPair`, `kind(u8) len(u8) bytes`):

| kind | what the app sends | what the chip has to make of it |
|---|---|---|
| 0 | the commissioning service data, 7 bytes | only a discriminator and a setup hash — enough to recognise the device, not to commission it |
| 1 | the bytes of the enhanced commissioning advertisement | the advertising form of the onboarding payload; the CHIP ESP32 code that parses it lives in the **S3-only** BLE commissioning path, so on the C6 it has to be written by hand |
| 2 | the payload of a QR code (the 11 packed bytes) | the CHIP setup payload is parsed from the **`MT:…` text** (`SetupPayload::FromStringRepresentation`, the QR parser), so the chip either re-encodes these bytes to base38 or the wire form carries the text itself — a decision for the implementation |

For the on-network path the chip needs the **setup PIN** and the **discriminator**
instead of a payload. The app has both already (`decodeMatterQr` reads the PIN
and the discriminator out of the QR payload; the BLE service data carries the
discriminator), so if that path is the one that survives the RAM gate, the
protocol grows one more kind — a small change, better made when the chip side
exists.

**The RAM gate — the budget is measured, the controller's own footprint is
not.** What can be measured without hardware was measured on this machine, from
the linker map of the thread-c6 build (`firmware/thread-c6/build/keystone_thread_c6.map`,
build of 03.10.2026):

| what | bytes | note |
|---|---|---|
| SRAM the app may use (`sram_seg`) | 452 112 (441.5 KB) | the C6's internal SRAM window, minus what the ROM and the bootloader keep |
| static D/IRAM of the bridge as it is | 194 184 (189.6 KB) | `.dram0.data` 12 552 + `.dram0.bss` 87 824 + `.iram0.text` 93 804 + `.iram0.data` 4 |
| what is left for the runtime heap | 257 928 (251.9 KB) | before the FreeRTOS stacks, the heap bookkeeping and the driver's buffers |
| flash (text + rodata) | 1 564 576 (1 528 KB) | of the two 1.92 MB slots |

So a CHIP controller on this chip inherits a budget of **~250 KB of heap** — and
that budget has to hold the Matter stack, a live CASE session, and the ≥32 KB
margin of the stop criterion at the same time.

The vendor's own configuration points the same way. In esp-matter `release/v1.6`,
`examples/controller` ships `sdkconfig.defaults.esp32s3` and
`sdkconfig.defaults.esp32s31` — **there is no C6 configuration** — and its
RAM-optimised build turns on `CONFIG_SPIRAM` together with
`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`, i.e. it moves the Matter
library's BSS into external RAM, which the C6 cannot do (no PSRAM). The docs'
"RAM and Flash Optimizations" page says the same for controller and
Thread-Border-Router applications with PSRAM.

**Not measured, and not measurable on this machine:** the static DRAM of a
controller build, and the free heap during a live CASE session. The first needs
the esp-matter image — 5.76 GB compressed, ~13 GB unpacked — while this Mac has
3.1 GB free on a full disk; the second needs a board and a real Matter device
(nothing is connected here). Until both are measured the verdict is **no-go for
the commissioner on the C6 as it is**: the vendor ships the controller for
S3 + PSRAM, and ~250 KB would have to hold the whole CHIP controller stack next
to a bridge that already takes 190 KB. Two ways to change that verdict:

- **F1 — slim the bridge**: every bridged endpoint costs RAM and flash;
  `CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT` is 22 today.
- **F2 — a second C6 as a controller-only node**: the ~250 KB is then not
  shared with the bridge, but that node needs its own Thread path.

**Measured on the Linux dev box 04.11.2026 (branch `experiment/commissioner-on-s3`
commit `a11c223`).** The static DRAM was measurable on this machine because
Docker + the esp-matter image are here, so the same gate that could not be run
on the Mac was run and gives real numbers for the **S3** path (F5 — commissioner
on brain-s3, not on the C6):

| what | bytes | note |
|---|---|---|
| S3 internal DRAM (`dram0_0_seg`) | 341 760 (334 KB) | after the boot ROM reservations |
| brain (pre-Matter) static DRAM | 165 723 | `.bss` 57 312 + `.text` 78 519 + `.data` 29 892 (commit `63bf9c1`) |
| with the controller called | 336 451 | `.bss` 209 584 + `.text` 101 991 + `.data` 24 876 |
| controller's own static cost | **+170 728** | almost all of it `.bss`: fabric table, session manager, DNS-SD caches, ACL |
| DRAM left after the call | 5 309 B | the slack for DMA / ISR / things that must be internal |
| flash image | 1 945 880 (1.86 MB) | 20 KB free in the 1.92 MB OTA slot |
| flash cost of the controller | +685 KB | `.text` 856 → 1407 KB (+551), `.rodata` 279 → 395 KB (+115) |

What this means for F5 (commissioner on brain-s3 — the one the F-list above
does not have a name for):

- **RAM gate: cleared, barely.** The controller's ~170 KB static BSS does
  fit, but only after `EXT_RAM_BSS_ATTR` on `g_ev_ring` moved 6 KB of our own
  BSS to PSRAM — that is what turned a 992-byte overflow into 5 309 B of
  slack. Heap during a live CASE session is still not measured (no device
  connected). The ~250 KB "controller heap budget" the F-list mentioned now
  lives in PSRAM via `CONFIG_ESP_MATTER_MEM_ALLOC_MODE_EXTERNAL` +
  `MBEDTLS_EXTERNAL_MEM_ALLOC` + `BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL`; the 5 KB
  internal slack is only for allocations that refuse PSRAM.
- **Flash gate: tight.** 20 KB free in a 1.92 MB OTA slot. Adding the real
  pairing path (QR decode, the Rendezvous state machine, UDC, Zigbee→Matter
  mirroring on this chip) will not fit the current slot. Choices then are
  **F1'** — shrink the brain image (some application state can move to PSRAM
  the same way `g_ev_ring` did, and the status LED / relay client / websocket
  console paths each carry their own tables) — or **F5' — go to an 8 MB flash
  variant of the S3-Zero** (the Waveshare S3FH4R2 is 4 MB; a plain S3 module
  with 8 MB keeps the same pinout and PSRAM).

**Flashed and booted on the real brain-s3 04.11.2026 (commit `2ca3ab7`, with
the console command `matter_pair`).** The *runtime* RAM picture turned out to
be worse than the linker map said — the static gate had slack, but the live
heap did not:

```
I (660) heap_init: At 3FCDA330 len 0000F3E0 (60 KiB): RAM
I (661) heap_init: At 3FCE9710 len 00005724 (21 KiB): RAM
I (661) heap_init: At 3FCF0000 len 00008000 (32 KiB): DRAM
I (799) matter: heap before bringup: 39135 B internal
I (829) BLE_INIT: Malloc failed
E (829) BLE_INIT: esp_bt_controller_init -4
E (829) chip[DL]: Disabling CHIPoBLE service due to error: b
I (1949) matter: controller up: heap 1939 B (-37196 B), psram free 2045172 B
Guru Meditation Error: Core 0 panic'ed (LoadProhibited).  → crash-loop
```

What that says:

- internal RAM is handed out as **three non-contiguous pools** (60 + 21 + 32 KB),
  not one. The BLE controller (`libbtdm_app.a`) asks for its ~30 KB of HCI/LLCP
  buffers as a **single contiguous block from internal RAM**, and no pool is
  big enough once the brain's own startup has run. `BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL`
  only moves the NimBLE **host**; there is a separate knob for the controller
  (`CONFIG_BT_CTRL_HCI_...`, undocumented in esp-matter) that we did not set.
- `esp_matter::start()` itself consumes 37 KB of what little internal heap
  remained (nvs opens, mDNS tables, Operational-Credentials storage, test DAC,
  CASE server setup) and leaves **1939 B of internal RAM live** before
  anything else wakes up. Matter does bring up (fabric 0x2 is retrieved, CASE
  server enables, operational node is advertised on mDNS), but there is
  nothing left for the first scheduled task that wants internal memory, so
  the brain panics in under a second.

**Verdict of that run: option A did not cross even the PASE step on this
hardware** — the BLE radio never came up. The brain reverted cleanly to its
PlatformIO image (1.37 MB, no Matter) and runs normally; nothing in NVS or
Zigbee state was affected.

**But the radio does come up — three fixes (05.11.2026, working tree of
`experiment/commissioner-on-s3`).** All three causes above are gone, and the
BLE stack is provably alive on the real board:

| fix | what | why |
|---|---|---|
| the controller singleton → PSRAM | `matter_controller_client::s_instance` tagged `EXT_RAM_BSS_ATTR` (patched in the container, `scripts/matter-build.sh`) | the singleton embeds a whole `CHIPDeviceController` — ~130 KB of internal `.bss`, more than half of what the radio needs in one block |
| the brain's own tables → PSRAM | `bus`, `reg`, `coord`, `sm`, `disp`, `monitor`, `rules`, the NVS/scene/timer buffers, the relay RX buffer … all `EXT_RAM_BSS_ATTR` | the brain's own `.bss` sat on top of the three small internal pools |
| BLE slimming + a different `app_main` order | one connection, no ISO / privacy / extended / periodic advertising, minimum buffer counts, and the Matter bring-up **before** the Wi-Fi driver starts | the BLE controller wants one contiguous ~30 KB block of internal RAM, and the Wi-Fi driver, started first, was fragmenting the big pool |

The last one is the subtle one: the S3-Zero hands out its internal RAM as
**three non-contiguous pools** (60 + 21 + 32 KB), the radio asks for its
HCI/LLCP buffers as *one* contiguous block, and the Wi-Fi driver split what
was left. Bringing Matter up first — and only then starting the Wi-Fi driver
— gives the radio its block. The boot now reaches:

```
matter: app_main entry: heap 269391 B internal, largest block 204800 B
matter: heap before bringup: heap 253903 B internal, largest block 196608 B
matter: after esp_matter::start: heap 141583 B internal, largest block 81920 B, psram free 1838396 B
matter: controller up: heap 115847 B (-138056 B), largest block 55296 B, psram free 1773896 B
chip[FP]: Fabric index 0x2 was retrieved from storage … NodeId 0x000000000001B669
chip[IN]: CASE Server enabling CASE session setups
NimBLE: GAP procedure initiated: discovery
NimBLE: duration=60000ms
BLE Scanner: 02 01 1a 02 0a 0c 0b ff 4c 00 10 06 …
```

Compare that with the first attempt, where the controller came up with **1939 B**
of internal heap and the radio had **no** block at all: the radio now gets a
55 KB contiguous block and **115 KB** of internal heap is still live afterwards
(the case session's own peak is still unmeasured — that needs a device).

**The scan ran — and the device was in range the whole time.** The 60 s
window catches live advertisements from the neighbourhood, and among them the
**TIMMERFLOTTE itself**: Matter commissioning service data (0xFFF6) with
vendor 0x117C (IKEA) and product 0x8005 — which *is* the TIMMERFLOTTE
(matter-survey: "IKEA of Sweden TIMMERFLOTTE temp/hmd sensor", vendor
0x117C, product 0x8005). Its advertising discriminator is **0x0239**.

Why CHIP never connected to it: the discriminator and the PIN were read off
the manual pairing code **as if it were "discriminator then PIN"** — it is
not. The Matter manual code is bit-packed (CHIP `ManualSetupPayloadParser`:
chunk1 = 1 digit, chunk2 = 5, chunk3 = 4, the last character is a Verhoeff
check digit), and it carries only a **4-bit short discriminator** (the top
nibble of the 12-bit one) plus a 27-bit PIN. Decoding the device's code the
way CHIP does gives short discriminator 2 — and the sensor advertises
0x0239, whose top nibble is 2. The device matched all along; our parameters
were wrong, and CHIP only ever logged `chip[BLE]: Discriminator did not
match`.

**The earlier "not a single Matter service-data AD" was our own parsing bug.**
`ESP_LOG_BUFFER_HEX` prints a multi-line hex dump, so concatenating the dump
line by line and re-syncing the AD structures desynchronised them. A
self-synchronising AD walker over the same log finds 15 (resp. 9) Matter
commissioning advertisements — exactly the number of CHIP's own
"Discriminator did not match" messages in the same log. The radio, NimBLE
and CHIP's scanner all work.

So the option-A verdict is **"the stack is alive, our parameters were
wrong"**, not "the BLE radio never comes up". The proof line to wait for is
`pairing_command: PASE session establishment success` — the controller prints
it when SPAKE2+ has finished against a real device. Until the sensor
answers, the CASE-session heap is still unmeasured.

**Four traps worth writing down.**

1. **The GCC/NOLOAD trap.** `EXT_RAM_BSS_ATTR` puts an object into
   `.ext_ram.bss`, which is a **NOBITS** section: zeroed at boot, never
   loaded from flash. A namespace-scope object with a constant-initialisable
   constructor is **constant-initialised** by GCC, and its vtable pointer is a
   *constant* emitted into the object's own section — which NOLOAD never
   loads. The vptr stays 0 and the first virtual call faults
   (`LoadProhibited`, EXCVADDR 0x8). `core::EventRing` (`g_ev_ring`) hit
   exactly that. The rule: **only plain data arrays and objects whose
   constructor runs at runtime may carry the attribute** — a function-local
   `static` with a non-trivial constructor is initialised at run time and is
   fine.
2. **A failed scan leaves the commissioner "busy".** CHIP reports
   `OnPairingComplete` only once a device has actually connected
   (`RendezvousCleanup` returns early while `mDeviceInPASEEstablishment` is
   null), so after a scan that found nothing the pairing delegate stays
   registered and the next attempt is refused with "There is already a
   pairing process" (esp_err 259). The firmware now calls `StopPairing()`
   (resets the pairer) and `RegisterPairingDelegate(nullptr)` before every new
   attempt, and has a `matter_pair_cancel` console command to abort a running
   attempt — both verified on the board: after a cancel the next
   `matter_pair_ble` starts again instead of answering 259.
3. **A cancel does not stop the radio.** CHIP's NimBLE layer implements
   `BLEManagerImpl::CancelConnection()` as `CHIP_ERROR_NOT_IMPLEMENTED`, so
   `StopPairing()` resets the pairer but leaves the GAP scan running until its
   60 s window expires. An attempt started right after a cancel therefore
   fails with `Failed to start a BLE scan: 3` →
   `PASE session establishment failure: Matter-Error CHIP:0x00000003` — the
   error is CHIP_ERROR_INVALID_STATE, not a device problem. Either let the
   old scan expire or reboot the brain (`DTR=False` on the console port gives
   `rst:0x15`, and the console stays alive through the boot).
4. **A Matter manual pairing code is bit-packed, not "discriminator then
   PIN".** The 11-digit code (`DDDD-DDD-DDDD`) packs a version bit, a
   vid/pid-present bit, a **4-bit** discriminator, the PIN split 14 + 13
   bits, and a Verhoeff check digit — so the digits you can read carry the
   discriminator and the PIN in an unreadable form. Decode the code with
   CHIP's `ManualSetupPayloadParser` (the python reference `SetupPayload.py`
   does the same) and check the Verhoeff digit before touching hardware. The
   control case is the esp-matter test DAC code `3497-0112-332` → it must
   decode to discriminator 3840 and PIN 20202021.

**A hard limit of the S3's Bluetooth controller: no LE Extended Advertising.**
The ESP32-S3 uses the original ESP32 controller (`lib_esp32`), which has no
extended-advertising support at all — no ext-adv symbols in the controller
archive, no `ble_ext_adv_max_size` in the SoC capability struct, and
`CONFIG_BT_NIMBLE_EXT_ADV` off by default (it depends on
`BT_NIMBLE_50_FEATURE_SUPPORT`). CHIP's ESP32 commissioner scans with the
legacy `ble_gap_disc` only, so it can never see a device that advertises
*exclusively* via extended advertising (Matter 1.4 enhanced commissioning,
service data 0xFFF1). The TIMMERFLOTTE uses legacy 0xFFF6 and is therefore
commissionable from the brain — but a commissioner on this silicon has that
ceiling: for R3 it means "the brain's radio only ever sees legacy
advertisers".

**The flash gate needed -Os.** The controller does not fit the 1.875 MB app
partition at IDF's default optimisation (`-Og`): the image was 0x1e0650 —
1616 B over the slot, so the board did not boot at all.
`CONFIG_COMPILER_OPTIMIZATION_SIZE=y` (the vendor's own release setting)
brings it to **0x1de350** — 7344 B free. The switch lives in the Matter-only
overlay (`sdkconfig.defaults.matter`), so the normal PlatformIO build of the
brain stays untouched.

**The bridge ate the rest of the slot (15.11.2026).** With the Matter bridge
(`matter_bridge.cpp`, ~120 KB of cluster tables) the image is **0x1ef340 of
0x1f0000 — 0xcc0 (3 KB) free**, and IDF prints its "partition nearly full"
warning. It still links and is flashable, but there is no room left for the next
feature on this 4 MB part: the choice from the F-list is now real, not
theoretical — **F1'** (shrink the image) or **F5'** (an 8 MB S3 module).

**PASE reached — two more traps in CHIP's ESP32 NimBLE backend (05.11.2026,
hardware-verified).** The radio was alive and the parameters were right, yet
every attempt still died before PASE — and the brain rebooted on the way out.
Both causes are in CHIP's ESP32 BLE backend, and both are fatal only because
CHIP treats a *recoverable* condition as fatal:

| trap | what actually happens | fix (`scripts/matter-patches.py`) |
|---|---|---|
| the ATT MTU exchange "fails" | `HandleGAPConnect()` calls `ble_gattc_exchange_mtu()`; on the S3 it returns **2** = `BLE_HS_EALREADY` ("already in progress" — *not* a link failure), and CHIP maps that to `CHIP_ERROR_INTERNAL` → *"Disabling CHIPoBLE service due to error: ac"* → the BLE layer is deinitialised → the freshly established connection is **torn down by CHIP itself**, before the commissioner ever gets to PASE | keep the connection and log the reason: a smaller MTU is survivable, a dead connection is not |
| the connect timeout cancels a dead link | 30 s later `HandleConnectTimeout()` → `CancelConnect()` → `ble_gap_conn_cancel()` → `ble_hs_is_enabled()` reads the **deinitialised** NimBLE host context → `LoadProhibited` → the brain **panic-reboots** (reproducible every round) | skip `ble_gap_conn_cancel()` — the connection we would cancel is gone anyway |

The patches live in `scripts/matter-patches.py` and are applied inside the
container by `scripts/matter-build.sh` (each patch verifies the exact source
text it replaces and hard-errors if the upstream text is gone, so a future
esp-matter release cannot silently skip one). With them the brain talks to the
real TIMMERFLOTTE:

```
I (67421) chip[CTL]: Commission called for node ID 0x000000000001B66A
I (67541) chip[BLE]: Device Discriminator match. Attempting to connect
W (67741) CHIP[DL]: ble_gattc_exchange_mtu failed: 2 (keeping the connection)
I (67741) chip[DL]: BLE GAP connection established (con 1)
I (69191) chip[BLE]: GATT discovery complete status:0 conn_handle:1
I (70081) chip[EM]: <<< … Type 0000:22 (SecureChannel:PASE_Pake1)
I (70191) chip[EM]: >>> … Type 0000:23 (SecureChannel:PASE_Pake2)
I (70881) chip[EM]: <<< … Type 0000:24 (SecureChannel:PASE_Pake3)
I (71051) pairing_command: PASE session establishment success
```

That is the proof line of option A, reached twice in a row. The BLE stack, the
CHIP commissioner and the sensor's GATT server all work on the S3-Zero; the hub
itself keeps running on that image (Wi-Fi up, SNTP synced, 48 KB internal heap
+ 1.75 MB PSRAM free after the attempt). With the trust store of the next
paragraph the run goes much further — through attestation and the NOC, all the
way to the Thread step, which is where R3 picks up.

**Attestation is the next wall (05.11.2026 — passed).** The commissioning ran
past PASE and died in the certificate step:

```
I chip[CTL]: Received certificate chain from the device
I chip[CTL]: Successfully finished commissioning step 'SendAttestationRequest'
E chip[-]: Unable to find PAA, err: 4a, PAI's AKID: 6B:31:8C:FC:E9:99:…
E chip[CTL]: Error on commissioning step 'AttestationVerification': 'Error CHIP:0x00000020'
I chip[CTL]: Failsafe disarmed
I chip[CTL]: Commissioning complete for node ID 0x000000000001B66A: Error CHIP:0x00000020
```

The device's DAC is signed by a real PAA, and the commissioner's trust store
holds only the **two hardcoded Chip-Test PAA certificates**
(`CONFIG_ESP_MATTER_COMMISSIONER_ATTESTATION_TRUST_STORE` defaults to
`TEST_ATTESTATION_TRUST_STORE`). esp-matter offers three more:
`DCL_ATTESTATION_TRUST_STORE` (fetch the PAA from the CSA's Device
Certification List over HTTPS — `…/dcl/pki/certificates?subjectKeyId=…`),
`SPIFFS_ATTESTATION_TRUST_STORE` (the PAA in a `paa_cert` partition) and
`CUSTOM_ATTESTATION_TRUST_STORE` (our own implementation). The sensor is left
clean — the failsafe is disarmed, so it stays in commissioning mode and the
attempt can be repeated.

**Our own PAA trust store (05.11.2026, hardware-verified).** We took the custom
route: `firmware/brain-s3/main/matter_paa.{hpp,cpp}` implements
`chip::Credentials::AttestationTrustStore` with the **IKEA production PAA**
("IKEA of Sweden Matter PAA G1", 487 bytes of DER, taken from the CSA
certification list) compiled in and looked up by the key id the PAI's AKID names
— that is the PAA's own SKID. Three details cost a build each:

- the store has to be installed **before** `setup_commissioner()` — esp-matter
  reads `get_attestation_trust_store()` inside it
  (`firmware/brain-s3/main/main.cpp::matter_bringup`);
- `CONFIG_CUSTOM_ATTESTATION_TRUST_STORE=y` in `sdkconfig.defaults.matter` is
  **not enough**: kconfgen does not override a value that already exists in
  `sdkconfig`, and the choice had already been resolved to the test store — the
  resolved `sdkconfig` has to be switched as well;
- the declaration of `set_custom_attestation_trust_store()` sits behind
  `#ifdef CONFIG_CUSTOM_ATTESTATION_TRUST_STORE`, so with the wrong choice the
  call does not even compile ("is not a member of 'chip::Credentials'").

With the store in place the commissioning runs the **whole chain** — from PASE
through the certificate exchange to an operational credential — and stops only
where it has to, at the Thread step:

```
I chip[CTL]: Successfully finished commissioning step 'SendAttestationRequest'
I chip[CTL]: Performing next commissioning step 'AttestationVerification'
I chip[CTL]: Successfully finished commissioning step 'AttestationVerification'
I chip[CTL]: Successfully validated 'Attestation Information' command received from the device.
I chip[CTL]: Successfully finished commissioning step 'SendNOC'
I chip[CTL]: Performing next commissioning step 'ThreadNetworkSetup'
I chip[DMG]: Received NetworkConfig response, networkingStatus=1
E chip[CTL]: Error on commissioning step 'ThreadNetworkSetup': 'Error CHIP:0x000000AC'
I chip[CTL]: Successfully finished commissioning step 'Cleanup'
```

`ThreadNetworkSetup` fails because we deliberately hand over an **empty
dataset**: the brain has no 802.15.4 radio and no Thread network of its own, and
`networkingStatus=1` is the device refusing that empty dataset. This is the R3
wall, not a bug — it needs the dataset from the C6 (as a pure OTBR) over a new
hubproto message, and `pairing_ble_thread` with a real dataset in hand.

The device stays usable: the failsafe was armed for 60 s
(`ArmFailSafe response errorCode=0`) and the aborted run left it to expire on
its own, so the sensor reboots itself, forgets the operational credential it
was given and returns to commissioning mode.

**Flash is the constraint for the DCL route.** The image now ends at
`0x1deac0` — **0x1540 (5.4 KB) free** in the 1.875 MB slot — while the DCL client
pulls in the HTTP client, TLS and cJSON. The 4 MB flash has 128 KB unused
after `ota_1` (`0x3E0000…0x400000`), but that is not an app slot. So the DCL
route means F1' (shrink the image) or F5' (an 8 MB S3). The custom trust store
costs ~2 KB and fits today — but it is **vendor-specific**: every vendor we
want to commission needs its PAA added (or the DCL route, or the SPIFFS
partition with a folder of PAAs, once there is flash for it).

**A third trap: the console REPL's stack is too small for a commissioning call
(05.11.2026).** With the trust store in place the *next* attempt died
differently — the brain panic-rebooted with

```
***ERROR*** A stack overflow in task console_repl has been detected.
```

The console command called `esp_matter::controller::pairing_ble_thread()`
directly, so the whole CHIP call chain — the PAKE setup, the BLE bring-up, the
crypto — ran on the console REPL task's 8 KB stack, on top of the REPL's own
frames. The fix: the console command only checks the arguments and hands the
request to a dedicated task (`matter_cmd`, 12 KB of stack), which is created
while the internal heap is still one big block — the CHIP stack wants a large
contiguous chunk later on. The call itself needs **~3.7 KB** (the worker task
reports its own high-water mark), so the stack is comfortable now:

```
I matter: commissioning task up (12288 B of stack)
I matter: worker done (ESP_OK), 8588 B of its stack left
```

Verified on the board: with the task in place the commissioning runs the same
chain as before (PASE → attestation → NOC → `ThreadNetworkSetup`) and the hub
survives it — no stack overflow, no reboot, 34.5 KB of internal heap left
afterwards.

The price is 12 KB of internal RAM: the hub has **35.7 KB free** (was 48.8 KB)
and its largest free block is 25.6 KB (was 31.7 KB).

**R3: the Thread dataset comes over the link (05.11.2026 — written, not yet on
hardware).** `ThreadNetworkSetup` wants the **operational dataset TLVs** — the
bytes of the Thread network the device is supposed to join. The brain has no
802.15.4 radio and therefore no dataset of its own; the co-processor does (it
runs OpenThread and forms the network). So the dataset travels over the link:

| step | where | what |
|---|---|---|
| `THREAD_DATASET_REQ` (0x62) | brain → chip 0x02 | "give me your active dataset" |
| `THREAD_DATASET` (0x63) | chip 0x02 → brain | `len(u8) bytes[]` — the Thread TLVs as they are |

The chip side hands them over straight out of OpenThread
(`otDatasetGetActiveTlvs()`; 254 bytes — the Thread maximum *and* the size of
CHIP's own buffer, so one frame carries it). The brain checks them before
trusting them (`core::ThreadDataset`, portable and host-tested): the TLVs have
to parse exactly, and the three things a device cannot do without — the
channel, the PAN id and the network key — have to be in there. A truncated or
key-less dataset would otherwise make the device attach to nothing and fail
with a message that says nothing about the cause.

The commissioning then runs the same BLE path as before, but with a real
dataset in hand: `pairing_ble_thread(node_id, pin, disc, dataset, len)`. The
console command is `matter_pair_thread <node_id> <pincode> <discriminator>`: it
asks the co-processor, waits up to 15 s for the answer, prints the channel and
the network name, and only then hands the request to the `matter_cmd` worker.
The dataset lives in a static object, not on a stack: CHIP keeps the pointer
for the whole multi-minute commissioning.

**Two build fixes and one move, on the way to the image.** The thread-c6 image
did not build for two reasons, both in the container's CHIP sources: the ESP32
platform event header uses `chip::System::PacketBuffer` without including the
header that declares it (the file does not compile at all once esp-matter's BLE
controller is enabled — the fifth patch in `scripts/matter-patches.py`, now
applied for both apps), and CHIP's own sources are not portable enough for this
toolchain's format warnings (a `uint32_t` printed with `%u`) while the build
runs with `-Werror=all` — so the thread-c6 turns the format family off, like
the brain-s3 does.

And the console moved: in ESP-IDF 5.5 the C6's console *is* the USB-Serial-JTAG
peripheral by default, and `esp_console_new_repl_uart()` is declared only under
`CONFIG_ESP_CONSOLE_UART_DEFAULT` — the old REPL call did not compile at all.
The REPL (`thread>` with `factoryreset` and `reboot`) and the log output now go
to the same USB connector we flash through, which is exactly what the R3 test
needs: the thread-c6's answer has to be readable.

**Not yet on hardware.** The thread-c6 has to be connected and flashed with
this firmware — the board plugged in here is the zigbee-c6, and the C6s are
untouched under the standing rule «Пока не трогать C6». The brain's Matter
image ends at **0x1df2c0** — 0xd40 (3.3 KB) free in the 1.875 MB slot, so the
dataset path cost ~2 KB of the 5.4 KB that were free. The thread-c6 image now
builds again and fits with room to spare: **0x1b6110** (1.75 MB) in the 1.92 MB
slot, **0x29ef0 (168 KB, 9 %) free** — 175 KB smaller than the November build,
because the CHIP *controller* is not linked into the bridge image (the
commissioner lives in the brain; the bridge is a server). What the answer will
look like depends on the co-processor's own Thread network: if OpenThread runs
there without an active dataset, the chip says so and the dataset cannot be
lent out yet.

**R3, second attempt: the co-processor becomes a pure Thread host (06.11.2026).**
The bridge code is out of the thread-c6 — the Apple Home side of it is what
took ~190 KB of static DRAM (SPEC §11, «the bridge is heavy»). What is left on
that chip is what it was always good for: an OpenThread instance with a real
802.15.4 radio. So the chip is now **the hub's Thread network host**:

- it forms (or keeps) the network `keystone-home` on channel 15 and stays the
  leader — its own log says `role=leader network=keystone-home`;
- the operational dataset lives in NVS (`thread_net`/`ds`), so a reflash of the
  chip does not change the network the devices were commissioned into (a fresh
  key would leave every device behind);
- it lends the dataset to the brain over the link (0x62/0x63, the table above),
  which is exactly what a Matter commissioner needs to hand a device;
- it answers `MatterPair` with `unsupported`: the CHIP stack is gone from this
  chip, the commissioner lives in the brain.

Two things about the OpenThread port on the C6 are worth writing down, because
both cost an afternoon:

1. **`esp_vfs_eventfd_register()` must come before `esp_openthread_init()`**
   (`max_fds = 3`). Without it the port does not come up at all, and the
   failure is silent — no OpenThread, no error.
2. **Every call into OpenThread has to hold the port lock**
   (`esp_openthread_lock_acquire()` / `_release()`), because the instance belongs
   to the OpenThread main-loop task: reading the dataset while the main loop is
   halfway through a dataset update gives you half a dataset.

**The dataset frame does not arrive (open).** The chip answers the request and
logs it — `sent the Thread dataset (109 bytes) to the brain` — but the brain
never sees it: `matter_pair_thread` waits out its 15 s and prints «no dataset in
15000 ms». Everything around it is proven:

- the **protocol** is proven by host tests — a 109-byte dataset through
  `encode_frame`/`FrameReader` (byte by byte and in one piece) and through the
  real `UartTransport` over `InMemoryLink` in the chip→brain direction
  (`libhubproto/test/test_payload_thread_dataset.cpp`,
  `core/test/test_uart_transport.cpp`; 411/411 host tests green);
- the **link** is alive in that direction — the brain sees the chip's telemetry
  (heap, uptime, tx_frames, crc_errors) and the chip's own log shows it
  answering the request, so the request reached the chip;
- the **frame** is the only big frame in the system (122 bytes on the wire; the
  telemetry frames are ~40), which is why it gets its own test.

The frame layer is silent when it drops a block, so "the frame was lost" and
"the frame never left the chip" look the same from the outside. Two
diagnostics were added for the next run:

- the chip says whether the frame was really written
  (`sent the Thread dataset (…) to the brain: written` / `WRITE FAILED`);
- the brain counts what its own link dropped (`UartTransport::bad_frames()`),
  logs it when the counter grows («link dropped frames: zigbee N, thread N») and
  prints it per chip in the `chips` console output (`crc_errors …, dropped …`).

With those two numbers the next run splits the case in two: the counter grows
→ the frame arrived and was rejected (COBS/CRC); the counter stays → the
frame never reached the brain's UART.

**One false lead, closed (06.11.2026).** The brain's console showed
`ROUTE_HOOK: Received RIO` / `prefix FD56:BFEE:8601:: lifetime 1800` every
minute or so, and the prefix looks exactly like an OpenThread mesh-local
prefix — as if the brain had joined the hub's Thread network. It has not: the
string is **lwIP's IPv6 NDP route hook** on the Wi-Fi interface (the tag
`ROUTE_HOOK` and the neighbouring format strings `Received RIO`,
`prefix %s lifetime %lu` sit in the brain's own image next to the Wi-Fi
strings), and the prefix is the ULA prefix the *home router* advertises. The
S3 has no 802.15.4 radio and no OpenThread at all (`CONFIG_OPENTHREAD_ENABLED`
is off; only `CONFIG_ESP_MATTER_ENABLE_OPENTHREAD` is on, which is the CHIP
stack's own knob).

**The probe (06.11.2026).** `scripts/thread-dataset-probe.sh` does the whole
round in one run: it finds the two boards by their USB MAC (the ports swap
when a board is re-plugged!), checks each board's console prompt (`home>` /
`thread>`) so the wrong one cannot be flashed, flashes the two rebuilt images
(without `erase_flash` — the Thread network and the chip's dataset survive),
asks the brain for the dataset and prints the lines that answer the question.
The images are built (thread-c6 623 KB, brain-s3 0x1df3f0 with 3 KB of flash
to spare) but **not yet flashed** — writing firmware to a board needs the
person's go-ahead.

**R3, third attempt: the dataset arrives, the device joins the Thread network,
the operational channel does not (07.11.2026).** Both boards were flashed with
the rebuilt images (the brain — ESP32-S3 on `/dev/ttyACM0`, MAC
`10:51:DB:5E:F8:94`; the co-processor — ESP32-C6, MAC `AC:EB:E6:DA:FC:08`;
the tty numbers swap when a board is re-plugged, so find them by MAC). Both
came up:

- the brain: `Wi-Fi IPv6 link-local address created` → `controller up (node
  112233, fabric 1, UDP 5580): heap 93779 B (-12096 B), largest block 31744 B`
  → **`bus fan-out: 9 subscribers (room for 12)`**. The ninth subscriber is
  the cross-chip forwarder — which is also what unpacks the Thread dataset —
  and with the old eight-slot table it was silently dropped. That was the real
  reason the dataset "never arrived": not the link, not the frame, a full
  subscriber table (`dropped 0` on both links the whole time);
- the chip: OpenThread up, `role=leader network=keystone-home`.

`matter_pair_thread 4660 39441506 569` on the brain:

```
matter: asked chip 0x02 for its Thread dataset, waiting 15000 ms...
matter: got the Thread dataset (109 bytes, channel 26, name 'keystone-home')
```

— **the frame from the co-processor reached the commissioner.** The open
question of 06.11 is closed.

The commissioning then went all the way, further than it ever has:

```
chip[BLE]: Device Discriminator match. Attempting to connect
CHIP[DL]: ble_gattc_exchange_mtu failed: 2 (keeping the connection)   ← the NimBLE patch
pairing_command: PASE session establishment success
AttestationVerification ✓  AttestationRevocationCheck ✓  ValidateCSR ✓
GenerateNOCChain ✓  SendNOC ✓
chip[CTL]: Successfully finished commissioning step 'ThreadNetworkSetup'
chip[CTL]: Successfully finished commissioning step 'ThreadNetworkEnable'
```

and the device **joined the Thread network**: the chip reports `0x76=4`
(leader) and `0x77=1` (one child — the sensor).

**The wall is now the operational channel (CASE).** The commissioner sends the
first CASE message to the device's Thread address:

```
chip[EM]: >>> Msg TX ... [UDP:[fd7c:568:d52b:1:ff4d:c458:f9f4:f3c8]:5540]
         --- Type 0000:30 (SecureChannel:CASE_Sigma1)
```

and gets nothing: four retransmissions die, `Session establishment failed for
<0000000000001234, 2>, error: 32` (timeout), CHIP extends the fail-safe and
retries. Why: the hub is on Wi-Fi, the device on Thread, and the only path
between them is the co-processor as a Border Router. The host→Thread direction
needs the BR to translate the host's address into a Thread address (the
MeshCoP Address Table — the "NAT" of a Border Router); without that
translation the Sigma1 has nowhere to go. The hub *does* learn the route for
the Thread prefix (`ROUTE_HOOK: prefix FD7C:568:D52B:1::`), so the prefix
advertisement works — what is missing is the address translation on the BR
side. Open for the next run:

- does this build's Border Router run the TREL/Address Table at all?
  `CONFIG_OPENTHREAD_BORDER_ROUTER=y` only arms the BR path; the translation
  is a separate mechanism in the border-router example;
- the chip's own `ot` CLI answers the question (trel/nat state) — but opening
  the C6's USB console resets it and the sensor has to rejoin, so read that
  state *before* a commissioning run, not after.

Side observations from the same run: the Zigbee co-processor is flapping (four
reboots in five minutes) and the IKEA plug (entity 0x0100) is offline —
`zigbee-c6: NWK addr lookup failed for entity 0x0100 (offline?)` — which
matches the plug being unplugged.

**The address translation is *not* the wall (07.11.2026, later the same day).**
Read in the OpenThread sources of the IDF 5.5 image and measured on the chip
(`thread` command on the co-processor):

- the network data publishes exactly **one** on-mesh prefix — the Border
  Router's own OMR prefix `fd7c:568:d52b:1::/64` (`omr prefix:
  fd7c:568:d52b:1::/64`, `omr in netdata: yes`, and the on-mesh table has only
  that one entry). The dataset's Mesh-Local prefix `fdc7:d07f:ab6f:6eef::/64` is
  *not* published as an on-mesh prefix;
- the sensor's operational address in the fabric is therefore the OMR one:
  `fd7c:568:d52b:1:ff4d:c458:f9f4:f3c8` = the OMR prefix + the IID of its
  Mesh-Local address;
- **OpenThread has no NPT/MLAT** (grepping the OT sources finds only the NAT64
  translator): it never swaps the OMR and ML prefixes. But it does not have to.
  `Ip6::IsOnLink()` answers "yes" for any address inside an *on-mesh* prefix,
  and the OMR prefix is exactly that — so `Ip6::DetermineAction()` sets
  `aForwardThread` and the packet goes into the mesh. The BR forwards to the
  OMR address, and the mesh resolves the device's RLOC16 from the IID (address
  query) as usual;
- the hub's side of the path works too: the co-processor advertises the OMR
  prefix upstream as a RIO, and the brain's Matter stack keeps it in its route
  hook (`ROUTE_HOOK: prefix FD7C:568:D52B:1::`) with the gateway = the
  co-processor's backbone link-local `fe80::aeb:e6ff:feda:fc08`.

So the "NAT" the previous entry looked for is not needed for the host→Thread
direction. The missing piece is one hop earlier: **the Sigma1 never reached the
co-processor's OT stack at all** — `br counters: in_unicast=0 pkt/0 B
out_unicast=0 pkt/0 B` (the OT border-routing counters: *in* = from the mesh,
*out* = into the mesh).

Two more measurements from the same day:

- the co-processor's **reset reason** after the previous run is `interrupt
  watchdog` — a hang, not a brownout. It did **not** repeat when only the
  dataset was requested (`sent the Thread dataset (109 bytes, 110 byte
  payload) to the brain: written`, and the chip kept running afterwards), so
  whatever hung it needs the commissioning traffic, not the dataset;
- the **partition ID no longer churns**: `0x851f9b0` is the same before and
  after a reboot (the earlier churn — `0x6076210b → 0x707e2214 → 0x751bb2fe` —
  was from before the dataset was kept in NVS);
- the sensor is **detached** (`children=0`) and **no longer advertises BLE** —
  the commissioning scan of 07.11 sees only other devices' advertisements. A
  new commissioning therefore needs a **factory reset of the TIMMERFLOTTE**
  (the physical button), after which it advertises again and can be
  commissioned into our fabric once more.

**A diagnostic for the hop that failed** (new console command on the brain,
Matter build only):

```
ip6                 the Wi-Fi interface's IPv6 addresses
ip6 <address>       the route lwIP would take (netif + gateway), from the Matter stack's route hook
ip6 probe <address> [port]
                    send one UDP datagram and report what lwIP made of it
```

`ip6 probe` is the cheap way to answer "does a packet reach the mesh?": the
co-processor counts what enters the mesh (`out_unicast`), so a probe plus a
`thread` command on the chip settles the question without a device — and
without touching the sensor.

**F3 (the Linux brain, SPEC §11) stays the fallback that needs no new
hardware**, and F4 (the app shows the device and its QR payload; the person
adds it to Apple Home with the Home app) needs no chip work at all.

**Where a Matter device ends up: a fabric, not a bridged endpoint.** A Matter
bridge aggregates *non-Matter* devices as its own endpoints — that is exactly
what our C6 does today with the Zigbee devices. A native Matter device cannot
be aggregated that way: it joins a fabric as a node in its own right, and a
device belongs to a fabric through its administrator. So the plan's step "make
a bridged endpoint for a Matter device in the Apple Home fabric" is not
something a bridge can do. What is possible:

- **Apple Home's fabric** is administered by the phone — the Home app reads the
  QR, runs the BLE handshake and issues the credentials. Our hub's operator
  credentials cannot add a node to it; commissioning into a fabric is the
  administrator's act, and the administrator here is the phone. (An operator may
  control the nodes its ACL allows, but that is not a right to add new ones,
  and relying on Apple granting one is not a plan.)
- **A fabric of our own** — if the hub runs a Matter commissioner with its own
  fabric admin, it can commission the device into *that* fabric. Then the
  device is controllable from the Keystone app (it becomes an entity in the
  registry, like a Zigbee device), but it is a different fabric from Apple's,
  so Home does not see it.

A device can sit in both fabrics (Matter allows multi-admin), but each fabric
needs its own commissioning pass: the Home app for Apple's, the hub for ours.
That is why the app's "Add to the hub" must not promise that the device will
appear in Apple Home — and why the phone's Bluetooth read stays useful even in
the F4 variant: it identifies the device and carries the payload, and the
person adds it to Home with the Home app exactly as they would without us.

**The wall was the missing interface, not the address translation (07.11.2026,
evening).** `br counters: in_unicast=0` means the packet never got into the
OpenThread stack — and the reason is now read out of the IDF 5.5 sources and
confirmed on the chip:

- our co-processor started the stack with the **legacy** `esp_openthread_init()`.
  That call brings up the platform, the instance and the radio — and **no lwIP
  interface**. The "ot" netif is made by the modern `esp_openthread_start()`:
  its worker task does `esp_netif_new(&config->netif_config)` and
  `esp_netif_attach(netif, esp_openthread_netif_glue_init(...))`
  (`components/openthread/src/esp_openthread.cpp`, `ot_task_worker`). The IDF's
  own Border Router example (`examples/openthread/ot_br`) uses exactly that
  call, with `.netif_config = ESP_NETIF_DEFAULT_OPENTHREAD()`;
- without that netif lwIP has **no interface into the mesh at all**: the next
  hop for a mesh address cannot be resolved (`nd6_get_next_hop_entry()` →
  `ERR_RTE`), so every backbone packet to a mesh address dies in lwIP before
  the OpenThread stack sees it. The chip's own `thread` command said it
  plainly: `ot netif: none`;
- the netif also needs an **address** of the prefix the mesh lives in, or lwIP
  has no on-link route. That address is what the SLAAC module forms out of the
  OMR prefix the BR publishes (the BR flags it `mSlaac`). The module is **not
  in the IDF build of the OT core**: `OPENTHREAD_CONFIG_IP6_SLAAC_ENABLE`
  defaults to 0 in `openthread/src/core/config/ip6.h`, so neither
  `slaac_address.cpp` nor its notifier hook is compiled in. Upstream's own
  Border Router config (`openthread/examples/config/ot-core-config-check-size-br.h`)
  turns it on. Ours does too, through a custom OT config header:
  `main/esp_ot_custom_config.h` (`#define OPENTHREAD_CONFIG_IP6_SLAAC_ENABLE 1`)
  plus `CONFIG_OPENTHREAD_HEADER_CUSTOM=y` and the path/file name in
  `sdkconfig.defaults.esp32c6`.

So the change on the co-processor is: start the stack with
`esp_openthread_start()` (and let it run the main loop in its own task — our
own `ot_mainloop_task` is gone), and keep the SLAAC module in. The first boot
of that image confirms the interface exists: `OPENTHREAD: OpenThread attached
to netif`.

**Two more traps of that same boot (both fixed).** The image with the netif
froze right after `the Thread role is enabled`, with the console dead (the
`thread` command waits on the OT lock) and the Wi-Fi gone at the 27th second
(`bcn_timeout`):

- the freeze was a call to `esp_openthread_set_backbone_netif()` made **under
  the OT lock** — the IDF's example calls it in the same place, but there it is
  a no-op for us: the co-processor had already been given its backbone netif
  (right after the stack came up), and the second call did nothing good. The
  backbone netif is now handed over once, outside the lock, right after
  `esp_openthread_start()`;
- the Wi-Fi loss was the **coexistence arbiter**: on the C6, Wi-Fi and 802.15.4
  share one radio, and the 802.15.4 side goes active the moment the Thread
  role is enabled. The arbiter was armed only *after* the Border Router
  started — long after the radio had begun to starve the Wi-Fi. It is now
  armed **before** the role is enabled (in `thread_network_task`, right before
  `thread_bring_up()`), so the Wi-Fi keeps its access point.

The log lines around mDNS and the BR start were kept (`starting mDNS`,
`setting the mDNS hostname`, `starting the Border Router`) — the freeze above
was found by them, and the next freeze should be too.

**The second freeze was a deadlock between the OT lock and mDNS (07.11.2026,
night).** The image with the netif in it froze again — this time right after
`starting mDNS` — and the Wi-Fi died 13 s later (`bcn_timeout`,
`wifi:state: run -> init`). The cause is in the IDF sources, and it is a real
deadlock, not a slow call:

- `esp_openthread_lock_acquire()` takes **two** recursive mutexes
  (`components/openthread/src/esp_openthread_lock.c`): `s_openthread_mutex` and
  `s_openthread_task_mutex` (the task-switching lock). The OpenThread main
  loop takes the same lock around every iteration
  (`esp_openthread.cpp`: `esp_openthread_platform_process()` +
  `otTaskletsProcess()`), so while we hold it, **the OT stack does not run at
  all**;
- the tx path of the "ot" netif takes the task-switching lock too
  (`esp_openthread_netif_glue.c`: `openthread_netif_transmit()`), so with the
  lock held, any lwIP packet that goes out through that netif blocks;
- `mdns_init()` is an lwIP thing: it waits for the lwIP thread
  (`mdns_priv_if_init()` → `tcpip_api_call(pcb_if_init_lwip, ...)`, which joins
  the ff02::fb multicast group and sends the MLD report).

So: our task holds the OT lock and waits for the lwIP thread; the lwIP thread
can end up in the "ot" netif's tx path and waits for the task-switching lock we
are holding. Neither ever gets there — and the Wi-Fi driver, starved of the
lwIP lock, stops seeing beacons.

The fix is to keep the OpenThread lock away from anything lwIP-ish: the mDNS
start is now a separate step (`thread_bring_up_mdns()`) that runs **outside**
the lock, and only the Border Router call itself takes the lock, for its own
duration. Verified on the chip: `mDNS is up` → `mDNS hostname is 'keystone-br'`
→ `Border Router is up (SRP server + DNS-SD + border routing)`, the Thread
role comes up as **leader** on `keystone-home`, the Wi-Fi keeps its access
point (no `bcn_timeout` any more) and the netif reports `OT_STATE: netif up`.

**And the mDNS step has to come BEFORE the Thread role, not after.** The Border
Router publishes its Thread network as `_meshcop` the moment the OT state
changes (`esp_openthread_state.c` → `esp_openthread_publish_meshcop_mdns()`),
and that publish needs the mDNS **hostname** to be there already — the mDNS
component keeps every service under the hostname, and a service published
without one is dropped without a word (`Failed to publish meshcop mdns
service`). In the boot order above the hostname was set *after* the role was
enabled, so the publish was lost: a raw mDNS query on the LAN
(`_meshcop._udp.local`) gets an answer from Apple's Border Router and from
other Matter devices, but **nothing from our co-processor (192.168.0.201)**.
The order is now `mDNS + hostname` → Thread role → Border Router.
**Not yet verified on the hardware** (the image with this order is built; the
flash needs the go-ahead).

**Not yet re-verified on the hardware**: with the netif in place, the
Sigma1 has to reach the mesh at all (the BR counters must start moving), and
the CASE session has to come up. That needs a **factory reset of the
TIMMERFLOTTE** (the physical button — the sensor is detached and no longer
advertises BLE) and a fresh `matter_pair_thread <node_id> <pincode>
<discriminator>` on the brain.

**The CASE destination was the device's OMR address all along (08.11.2026).**
The raw log of the failing run (not a summary of it) says:

```
159:I (741173) chip[DIS]: UDP:[fd7c:568:d52b:1:ff4d:c458:f9f4:f3c8%st1]:5540: new best score: 3 (for B9208C6B9B867EED-0000000000001234)
162:I (741353) chip[EM]: <<< ... [UDP:[fd7c:568:d52b:1:ff4d:c458:f9f4:f3c8]:5540] --- Type 0000:30 (SecureChannel:CASE_Sigma1)
```

and the co-processor's console for *that* network said:

```
mesh-local prefix: fdc7:d07f:ab6f:6eef::/64
omr prefix:        fd7c:568:d52b:1::/64
on-link prefix:    fd5e:986a:bb23:be7e::/64
```

So `fd7c:568:d52b:1::/64` was that network's **OMR (routable, domain) prefix** —
its mesh-local prefix was `fdc7:…`. The address only *looks* mesh-local:
`fd7c:568:d52b:1::/64` is Thread's **default** mesh-local prefix (RFC 6603),
which is why two readings of the same line disagreed for a week.

⇒ **No address translation is needed — and none could help.** The device was
addressed correctly; the packet had nowhere to go. Two things were missing that
day, and both had to be fixed:

- the brain had **no route** to that network's OMR prefix. The BR advertises
  its own OMR prefix upstream as a RIO, and the brain picks it up with CHIP's
  route hook (`ROUTE_HOOK: Received RIO / prefix FD3C:1C91:4A38:1:: lifetime
  1800`) — but only while that network is the current one. The network was
  reformed in between (old OMR `fd7c:568:d52b:1::/64`, current
  `fd3c:1c91:4a38:1::/64`), so the RIO the brain held pointed at a prefix the
  device was not in, and the packet died in the home router;
- the co-processor had **no lwIP interface into the mesh** (the legacy
  `esp_openthread_init()`), so even a routed packet would have died on its side
  with `ERR_RTE` before OpenThread saw it — hence `br counters: in_unicast=0`.

Both are in place now: the "ot" netif exists and holds an address *in* the
OMR prefix (`fd3c:1c91:4a38:1:788:e3e8:31d2:e757`), which is what lets lwIP
route into the mesh, and the brain's route to the OMR prefix is the BR's
link-local (`FE80::AEEB:E6FF:FEDA:FC08`).

**What is left is one physical action.** The sensor is detached
(`children=0`) and does not advertise BLE any more (the scan of 07.11 saw only
other people's advertisements), so it has to be **factory-reset** — the button
on the TIMMERFLOTTE — before it can be commissioned into the current network.
Then one `matter_pair_thread 4660 39441506 569` should put the Sigma1 out to
`fd3c:1c91:4a38:1:…`, and the co-processor's `br counters: in_unicast` is the
check that the packet really entered the mesh (and `out_unicast` on the way
back). If the counters move but CASE still fails, the next thing to look at is
the brain's **source** address: the packet has to leave with an address the
mesh can answer to (the on-link prefix the BR advertises), not with the Wi-Fi
link-local — that is what the brain's `ip6` command prints.

**The crash-loop recovery was re-forming the network behind our backs (08.11.2026).**
The co-processor keeps the Thread dataset in NVS, and NVS is also what the
crash-loop rule erases (`boot_id > 50` ⇒ `nvs_flash_erase()`): a wiped dataset
means a **new network** — a new PAN id, new keys, a new mesh-local prefix and a
new **OMR prefix** — and every device commissioned into the old one is orphaned
for good. It stays in a network that no longer exists, and the brain's route to
that network's OMR prefix points nowhere. The network was re-formed three times
in two days, each time with a different Ext PAN ID.

So the dataset is now read out **before** the wipe and written back **after** it
— only the crash-looper's leftovers are lost — and our own copy of the dataset
(`thread_net`/`ds`) is kept in step with the stack's on every boot, so there is
always something to restore. The **identity** of the network (its Extended PAN
ID) is in the boot log now (`the Thread network is e22c46678647f540 (channel 26,
109 bytes of dataset)`) and in the commissioning log on the brain: a network
that changed from boot to boot is visible at once instead of turning up as a
mystery a week later. Built, not yet flashed.

### 4. Data model — Matter endpoints on the C6

Matter controllers talk to endpoints, not to us. Two shapes:

- **Simple mirror**: for every registry entity on the brain, create a
  matching Matter endpoint on the C6 (light, on/off plug, occupancy sensor,
  ...). Attribute values live in Matter's local storage; the C6 pushes
  updates through cluster attribute writes when the brain says STATE
  changed. Downside: every attribute stored twice (brain + C6).
- **Pull bridge**: the C6 declares Matter endpoints but resolves reads by
  asking the brain over UART on demand. Slower per read, half the memory.
  Matter tolerates ~seconds of latency on attribute reads.

Realistic choice: **simple mirror**, cache-only, C6 is authoritative for
Matter, brain remains authoritative for the home's own state; a small sync
message (STATE_MIRROR or reuse STATE with `chip_id=0x02`) keeps them
consistent.

Every device_type in [zigbee-backlog](zigbee-backlog.md) needs a matching
Matter Device Type; since SPEC §6.1 was written Matter-cluster-shaped, this
is mostly a lookup table.

### 5. Bridge: brain registry ↔ Matter data model

Two directions:

- **Up**: STATE change in registry → C6#2 updates the corresponding Matter
  attribute → active Matter subscriptions push the change to controllers.
- **Down**: Matter command from a controller (e.g. "turn on light X") → C6#2
  receives it → sends `COMMAND(entity_id, on)` over UART2 to the brain → brain
  routes to C6#1 (Zigbee) → device → CmdAck path back → STATE mirror updates
  the Matter attribute → controller sees Success.

Failure surface here is huge (timeouts, retries, race conditions between the
Matter command handler and the brain's own CommandDispatcher). This is where
the [recovery](backlog.md) invariants matter: desired-state on the brain,
reconciler that closes the loop even if a mirror update is lost.

### 6. Commissioning UX

- **DAC / PAI / Certification Declaration** — Matter security roots.
  - Dev / test: esp-matter ships test roots that work out of the box; Apple
    Home will onboard the device with a "Uncertified Accessory" warning.
    Good enough for personal use and demos.
  - Production: CSA membership ($7000/year) + Certified Provisioning
    (signed CD, per-device DAC, factory provisioning line). Out of scope
    until, if ever, this becomes a product.
- **Setup code + QR** — hardcode a setup passcode + discriminator + generate
  the QR at build time. Printed on paper / shown on the brain console.
- **First-fabric flow** — user opens Apple Home → "Add Accessory" → scans QR
  → BLE pairing → Matter over Thread takes over.

### 7. Multi-fabric support

Matter's headline feature: one accessory in Apple Home + Google Home + Alexa
at once. Costs ~30 KB RAM per fabric on the C6. esp-matter supports up to
5 fabrics by default; may need to raise / trim in sdkconfig.

### 8. Matter OTA (updating the C6#2 itself)

Separate from Zigbee OTA. Matter has its own OTA Provider / Requestor. Not
critical for MVP, worth planning before shipping.

### 9. Firmware updates of *bridged* devices

Matter has no standard way to update the firmware of a **bridged** device (a
Zigbee bulb behind the bridge): the Software Update clusters belong to the
node itself, not to the endpoints it bridges. So the Zigbee OTA the hub now
does (docs/ota.md) has no Matter-side representation — the progress is visible
in the app and the console only. Nothing to implement, but worth remembering
before someone looks for the missing Matter cluster.

### 10. One hub, one interface: every device as a bridged endpoint

The goal: when the hub joins Apple Home / Google Home / anything else, the
outside world sees **one accessory — the hub** and every device behind it as
an endpoint on it. Not one Matter accessory per device, not a mix of
"this one is Zigbee, this one is Matter, this one is this hub" — one hub
whose UX is the same whichever radio a device runs on.

**Half of this already exists.** `brain-s3`'s core bus is unified:
`core::EntityRegistry` holds every entity the same way, `Bus` carries the same
DECLARE/STATE/COMMAND/CMD_ACK whether a message came from the Zigbee
co-processor (chip 0x01), the Thread co-processor (chip 0x02) or the brain's
own Matter commissioner (pseudo-chip 0x03). The hub's own app already reads
everything through one protocol (`docs/app-protocol.md`). Internal
unification is done.

**What is missing is the external side.** `brain-s3` today runs Matter only
as a **controller** (it commissions others); it has no **accessory/server**
stack, so Apple Home has nothing to add. The thread-c6 used to serve that
role (aggregator endpoint 0x000E + dynamic bridged endpoints per Zigbee
entity), but that implementation came with ~190 KB static DRAM and we traded
it away in commit `b9e8897` to make thread-c6 a clean Thread host.

**The subtlety that worried the user: can a native Matter device become a
bridged endpoint on our bridge?** From the **same** fabric — no (it already
is a node of that fabric; a bridge endpoint would be a second representation
of the same thing). From **another** fabric — yes. Matter 1.3 § 9.13 says a
Bridge may expose "Matter nodes that are not part of the current Fabric
(e.g. Matter devices from another ecosystem's Fabric)." That is exactly our
shape: the hub owns one fabric, Apple Home owns another; TIMMERFLOTTE is a
node in ours; we re-publish it to Home's fabric as a bridged endpoint on the
hub's aggregator. Home Assistant's Matter Server does this today, which is
the practical confirmation that esp-matter-class stacks can run it.

Shape of the plan:

- Enable the server/accessory side of esp-matter on brain-s3 **in addition
  to** the controller. Two fabrics, both live:
  - **Fabric A (hub's)** — brain-s3 is the commissioner; real Matter devices
    (TIMMERFLOTTE) are nodes here.
  - **Fabric B (Apple Home's)** — brain-s3 is a commissioned accessory, and
    the only one it needs to know about.
- Build the data model in Fabric B: root endpoint + aggregator (device type
  0x000E) + one bridged endpoint per entity in `EntityRegistry`.
- Pick the device type per entity from the same table the app uses
  (`core::zcl_profile` for Zigbee, `core::matter::device_type` for Matter
  nodes we own). On/Off plug → Device Type 0x010A; temperature+humidity
  sensor → compose 0x0302 + 0x0307; etc.
- Route reads/writes/subscriptions on a bridged endpoint to `Bus` — the
  same Bus the console and the app already drive. STATE on Bus → attribute
  update on Fabric B; command on Fabric B → `Dispatcher::send` → Bus →
  CMD_ACK → attribute mirror.
- Setup code / QR for the hub itself (printed on a label or shown by the
  app). Open commissioning window for Fabric B on first boot when no admin
  has joined yet.

What makes this costly: **RAM**. After `esp_matter::start` + controller
up, brain-s3 has ~115 KB internal RAM free and 1.7 MB PSRAM. The server
stack, ACL, SRP, fabric-B CASE sessions and N bridged-endpoint cluster
servers all land on top. Before writing any of it, measure: build the
minimum server+aggregator+one bridged endpoint, flash, read the symbol map
+ `heap_caps_get_info`, decide whether it fits with room for growth
(~32 KB headroom, per the controller's rule of thumb). If it does not:

- F1 — split clusters: keep a **slim** per-bridged-endpoint cluster set
  (Identify + the one device-type cluster + Descriptor), drop every
  diagnostic cluster.
- F2 — **host the server on thread-c6 instead of brain-s3** — the setup
  that Phase 8 Stage D already proved. brain-s3 keeps the controller,
  thread-c6 adds back the accessory + bridge + aggregator; the hub bus
  already carries the entities and the Phase 8 wire to the bridge
  (`on_bus_forward`) is in git history, removed in `b9e8897`.
- F3 — move the brain to Linux (SPEC § 11); the RAM problem disappears,
  the Matter server runs as a normal process, and the hub keeps the same
  Bus. This is already the stated long-term direction, but it is a big
  step.

**RAM measurement (13.11.2026, hardware), thread-c6 as a pure Thread host
in steady state** (OT leader + Border Router + SRP + mDNS + Wi-Fi
coexistence + one child in the mesh). Uptime ~40 s.

| | bytes | KiB |
|---|---:|---:|
| sram_seg (chip total) | 452 112 | 441.5 |
| static (.iram0.text + .dram0.data + .dram0.bss) | 199 236 | 194.6 |
| heap free now | 224 488 | 219.2 |
| largest free block | 204 800 | 200.0 |
| minimum free since boot | 221 220 | 216.0 |

Two things about the shape of this heap: the **largest free block is
200 KB**, so the heap is not fragmented — CHIP's one-chunk allocation and
NimBLE's own ~30 KB chunk both fit as a single piece. And **peak usage
is 3 KB above the stationary** (minimum free vs current), so the
network's active life does not spike the floor — the 224 KB is honest.

**F2 Stage A, measured on the board (14.11.2026).** The Matter accessory
really runs on this chip now: root endpoint + aggregator (Device Type
0x000E), the CHIP server up and listening, the Border Router still leading
`keystone-home`, and CHIP publishing its own `_matter._tcp` service into the
Border Router's SRP server.

| | Thread host only | + Matter accessory | difference |
|---|---:|---:|---:|
| static (.iram0.text + .dram0.data + .dram0.bss) | 199 236 B | **238 780 B** | +39 544 B |
| heap free | 224 488 B | **157 020 B** | −67 468 B |
| largest free block | 204 800 B | **139 264 B** | −65 536 B |
| minimum free since boot | 221 220 B | **153 004 B** | −68 216 B |
| flash image | ~623 KB | **1 630 KB** (slot 1.92 MB) | 13 % slot free |

So the server stack costs ~40 KB of static DRAM and ~68 KB of heap, and
still leaves **136 KB in one contiguous block** — four times the 32 KB
headroom the budget asked for. The estimate above ("static +60–100 KB, heap
+30–50 KB") was pessimistic on the heap and about right on the static side.

Two things made it fit, and they are the same two things that make the F2
budget work:

- **No Bluetooth on the accessory.** The IDF links the BLE controller and
  the NimBLE host *whole-archive* — ~426 KB of flash — and the controller
  wants one ~30 KB contiguous block of internal RAM. The hub's accessory
  does not need BLE: the **brain** commissions it over the LAN (on-network
  commissioning, mDNS discovery plus the setup code), and the phone never
  commissions the hub directly (the hub's fabric belongs to the brain; the
  BLE commissioner on brain-s3 is there to find *other* devices).
- **The cluster set is trimmed to the ones the bridge needs** (24 of 139;
  the list comes from esp-matter's own symbol list, see
  `scripts/gen-cluster-exclusions.py`), and the whole image is built `-Os`.



**Verdict:** F2 is the recommended fork. The next moves are concrete:

1. ~~Cherry-pick the Matter accessory + bridge code that lived on
   thread-c6 before `b9e8827`~~ — **done in a different shape**: the
   accessory is new code (`firmware/thread-c6/main/matter_accessory.cpp`)
   next to the current Thread host + Border Router, not a cherry-pick.
   Stage A (root + aggregator, empty) is on the board; Stage B adds the
   bridged endpoints.
2. Restore `on_bus_forward` on brain-s3 so DECLARE/STATE/COMMAND for
   Matter-owned entities (chip 0x03) is mirrored to the thread-c6 bridge
   over UART, the same way Zigbee entities (chip 0x01) are mirrored today.
3. Setup code + QR for the hub itself. Print on the brain console; later
   the app shows it on first-run. The commissioning path is **on-network**
   (the brain finds the accessory over mDNS and uses the setup code) — the
   accessory itself has no BLE.
4. First-run flow: no admin has joined fabric B → open commissioning
   window on thread-c6 for N minutes; afterwards `matter_share`-style op
   from the app to re-open for a second admin.

The RAM measurement above lives in thread-c6 as the `heap` console
command — kept around so the budget can be checked against the next
build, not just this one. `status` (uptime, boot_id, reset reason) was
added next to it.

### Stage B — the bridge on the co-processor

The Matter server moved to this chip (F2), so the bridge moves with it: the
brain keeps the *registry* and the *commissioner*, the co-processor keeps the
*data model*. The split is already in place on both sides:

- **the brain** (`firmware/brain-s3/main/main.cpp::on_bus_forward`) mirrors
  the Zigbee chip's DECLARE / STATE / UNDECLARE to this chip and forwards our
  COMMANDs to the Zigbee chip;
- **this chip** (`firmware/thread-c6/main/matter_bridge.cpp`) turns a DECLARE
  into a bridged endpoint (the cluster set comes from
  `core/matter_plan.hpp`, the same portable plan the old brain-side bridge
  used), updates the endpoint's attributes from a STATE, drops the endpoint on
  an UNDECLARE, and sends a COMMAND to the brain when a controller writes an
  attribute.

The endpoint ↔ entity mapping is persisted by esp-matter's `app_bridge`
machinery (`keystone_bridged_device.cpp` carries the `(chip_id, entity_id)`
address), so endpoint ids survive reboots and Apple Home keeps its rooms.
The address is taken from the entity id's high byte (0x01xx = the Zigbee
chip), because the brain rewrites the chip id of the mirrored frames to ours
— the frame's own chip id no longer says who owns the entity.

The bridge is a separate translation unit (`matter_bridge.cpp`) and only
exists in the Matter build; the plain Thread host does not compile it.

**On the hardware (14.11.2026):** the image with the bridge is 0x1bf290
(1.83 MB, 134 KB of the 1.92 MB slot free — the bridge costs ~121 KB, mostly
the CHIP cluster implementations of the lamp / sensor / thermostat / EPM / EEM
endpoints). After flashing it:

```
matter_bridge: added ElectricalPowerMeasurement cluster to ep 2
matter_bridge: added ElectricalEnergyMeasurement cluster to ep 2
matter_bridge: bridge up under aggregator endpoint 1
matter_bridge:   bridge slot 0: endpoint 2 -> device entity 0x0100
matter_bridge: bridge table: 1 of 20 slots used
matter_bridge: STATE -> Matter ep=2 OnOff=0
matter_bridge: STATE -> Matter ep=2 ActivePower=0 mW
matter_bridge: STATE -> Matter ep=2 CumulativeEnergyImported=0 Wh
```

The endpoint was restored from NVS (the app_bridge table of the earlier
bridge) and the states of the plug (entity 0x0100) arrive as ordinary Matter
attribute updates. The metered plug got the switch + EPM + EEM cluster set —
the "a plug is a plug" rule of `core/zcl_profile.hpp` at work.

**Not verified yet:** the write path (a Matter controller writes an attribute
→ the bridge turns it into a COMMAND → the brain forwards it to the Zigbee
chip). The code is the port of the old bridge's (hardware-verified then), but
no controller has written to the new accessory yet — the brain's own bridge
only reads. Two things are needed for a test: the brain has to re-read the
accessory's descriptor (it does that at its own boot, so the brain needs a
restart after the endpoints exist) and something has to write — a phone in
Apple Home, or a small console command on the brain.

**Can Apple Home see the hub? Yes — as a second administrator.** The
accessory has no BLE (that is deliberate: −426 KB of flash), so the phone
cannot commission it from scratch. But the fabric of the accessory belongs to
the *brain* (it commissioned it over the network), and the brain can open a
commissioning window on it for another admin:

```
matter_share 0x0300 300
matter_bridge: opening commissioning window on node 0x0000000000001234 (entity 0x0300), timeout 300 s
controller: Open enhanced commissioning window finished
matter: entity 0x0300 is open for commissioning
matter: enter this setup code in Apple Home / Google Home:
```

The phone then adds the hub over DNS-SD (the Border Router reflects the
accessory's SRP record onto Wi-Fi) and types the 11-digit code — after that
Apple Home shows the hub as one accessory with the plug inside it. Two
obstacles stand in front of the test:

1. **The chip reboots every ~40–250 s** (the Pi's USB current cap — see
   below), and a reboot closes the commissioning window, so the window has to
   be opened again right before the phone tries.
2. **The brain models the accessory's own parts as hub entities.** The
   accessory's bridged endpoint (the plug) became entity **0x0300** — the
   same id the TIMMERFLOTTE sensor already had (`node 0x1234 -> 1 entities,
   first 0x0300`). In the F2 architecture the bridged endpoints are mirrors of
   the registry entities the hub already has (0x01xx), so the hub's own
   accessory must not produce a second copy of the plug; the brain should keep
   the node (it needs it for the share and for reads) but not turn its parts
   into entities. The id formula collides because the restore path and the
   commissioning path number their slots independently.

**Verified in Apple Home (14.11.2026).** The accessory can open the window
*itself* — the brain's Matter worker waits for a CASE session with the chip,
and while the chip keeps rebooting that worker never answers, so the brain
was stuck with "another Matter operation is in progress". A console command on
the chip does it without the brain:

```
thread> matter_share 300
chip[DIS]: Advertise commission parameter vendorID=65521 productID=32768 discriminator=3840/15 cm=1 cp=0 jf=0
commissioning window open for 300 s
add the hub in Apple Home and type the setup code 3497-0112-332
```

The phone adds the hub with that code (the accessory runs on the esp-matter
test DAC, so the manual code is the well-known `3497-0112-332`), and the hub
appears in Apple Home. **The whole F2 chain works, write path included:**

```
chip[ZCL]: Toggle ep2 on/off from state 1 to 0          <- the phone wrote the attribute
matter_bridge: COMMAND -> entity=0x0100 attr=0x01 value=0   <- the bridge -> the brain
#13  -180 s  command  matter  0x0100  on_off = off      <- the brain's event log (source: matter)
matter_bridge: STATE -> Matter ep=2 OnOff=0              <- and the state comes back
```

So: **Apple Home → the hub (an accessory on the co-processor) → the plug (a
bridged endpoint) → the bridge → the brain → the Zigbee chip → the device**,
and the state travels the other way. The phone is a second administrator
(`1:0000000058F7461F` in the accessory's fabric); the brain stays the first.

### The host, the network and what the reboots really were (15.11.2026)

**The USB power was the reason both C6s disappeared together.** `dmesg` on the
Pi says it plainly:

```
hwmon hwmon3: Undervoltage detected!
usb 1-2: USB disconnect, device number 13
usb 3-2: USB disconnect, device number 112
```

Two boards, two buses, the same millisecond: the Pi5 caps each USB port at
600 mA by default (`usb_max_current_enable` in
`/boot/firmware/config.txt`), and the C6s spike past that. The chip does not
crash — it hangs on the brownout and the watchdog resets it
(`rst:0x8 (TG1_WDT_HPSYS)`), which is why it looked like a firmware crash.
With `usb_max_current_enable=1` (1.6 A per port) and a Pi reboot: **zero
undervoltage events**, and the chips stopped flapping.

**The Thread network does not re-form on a reboot.** The partition id in the
log changes every boot, which looked like a new network — it is not. The
partition id is the id of the *fork partition* (it changes when the device
becomes the leader); the identity of the network is the extended PAN id and
the master key, and both survive:

```
before the reboot: ext pan id f3bc70d87aae6127   ml prefix fda60447:3582:7fd3::/64
after  the reboot: ext pan id f3bc70d87aae6127   ml prefix fda60447:3582:7fd3::/64
```

The crash-loop wipe (`boot_id > 50 ⇒ erase NVS`) keeps the network too: the
dataset is read out before the wipe and written back after it.

**What is left: the accessory does not publish itself over mDNS after a
reboot.** The boot log says:

```
mdns_responder: mdns_service_remove_for_host(1592): Service doesn't exist
chip[DIS]: Failed to remove advertised services: 5000105
```

CHIP asks the platform mDNS to drop the services it thinks it has, the
responder does not have them (it was just restarted), and CHIP treats the
error as fatal — so the accessory stays invisible and the brain cannot
resolve it (`Timeout waiting for mDNS resolution`). This is where the
"commissioning window" tests become flaky: the window opens, but the device
does not answer to its own name. The fix belongs in the CHIP side (tolerate
the removal error) — the same place as the other patches in
`scripts/matter-patches.py`.

**Tools that came out of it:**

- `scripts/kcon.py` survives a reboot: it reopens the port when the read
  fails *and* when the port goes quiet (after the USB re-enumeration the old
  handle reads nothing but does not raise), and `--follow-seconds` keeps the
  log open after a command — that is how the boot log is caught now.
- `scripts/flash-thread-c6-matter.sh --reboot-log` reboots the co-processor
  and catches its boot log (the port is looked up by MAC again — it changes
  when the USB re-enumerates), `--chip-cmd` sends a command to its console,
  `--nvs` reads the NVS partition off the chip.
- `scripts/nvs-inspect.py` reads an NVS partition image (namespaces, keys,
  how full the pages are) — that is how the dataset was found in the NVS.

### The brain must not model the hub's own bridge (15.11.2026)

With the Matter server on the co-processor, the brain reads the *accessory's*
descriptor and turns its parts into hub entities. That is wrong twice over:
the accessory's parts are the bridged endpoints of the devices the hub
already has (0x01xx…), so the app would show every device twice — and the
entity id it computed (0x0300) was the id of a real Matter device (the
TIMMERFLOTTE sensor), so one of them silently took the other's place.

The tell is the aggregator: the accessory's descriptor contains an endpoint
with the Matter device type **0x000E** (aggregator). A node with one is the
hub's own bridge:

- the brain keeps the node (it needs it: the commissioning window for a
  second administrator is opened on the *node*, and the reads go there), but
  models nothing of it;
- the entity ids are handed out from one space — the two paths that create
  them (a node commissioned in this session, a node restored from NVS) number
  their slots independently, so the ids are probed for a free one instead of
  computed;
- a node that is "modelled but has no entities" must not be read again and
  again — the restore loop looks for the nodes it has not modelled yet, not
  for the ones without entities.

**Note on the commissioning path:** the accessory is already in a fabric
(the brain's), so a fresh `matter_pair` on the brain ends in
`CHIP_ERROR_FABRIC_EXISTS` (0x7E) — and before the window is open it does
not even answer the PASE (it only acks the message). To commission it again:
`matter_share 300` on the co-processor (the window), then `matter_pair` on the
brain. To start over from scratch: `factoryreset` on the co-processor (it
erases the fabric; the Thread network survives — the dataset is read out
before the wipe and written back after it).


**And a host problem worth fixing first:** both C6s reboot together every
3–5 minutes. This is the Pi5's USB current cap (600 mA per port,
`usb_max_current_enable` is not set in `/boot/firmware/config.txt`): the
thread chip shows `rst:0x8 (TG1_WDT_HPSYS)` — the chip hangs on the power dip
and the watchdog resets it — and the zigbee chip goes with it. Raising the
cap to 1.6 A (`usb_max_current_enable=1` + a Pi reboot) should stop it.



The Stage A image kept crash-looping (boot_id 14→35, ~21 restarts in 10
minutes). The panic handler dies while printing its own backtrace, so the
console only ever showed "Load access fault" — the trace had to come from the
flash.

**Reading the dump.** `esp-coredump info_corefile` refused it because the
positional argument of the tool is the *program* ELF, not the core file; the
dump goes through `--core`:

```bash
esp-coredump info_corefile --core /dump/coredump.bin --core-format raw /build/keystone_thread_c6.elf
```

(Before that the dump was written into `build/`, which belongs to the
container's root and is not writable from the host — `scripts/coredump-inspect.py`
parses the raw format without the tool: tasks, stacks, the trap frame.)

**What the frame says.** The task that died is `@CHIP` (the CHIP event task,
8 KB stack, only 560 B used — no stack overflow):

| | |
|---|---|
| `mepc` | `0x4205e648` — `chip::app::SimpleSubscriptionResumptionStorage::Init`, its prologue |
| `mcause` | **2 — illegal instruction** |
| `mtval` | `0x8484` — a compressed `c.fsd`, i.e. an *FPU* instruction, which the ESP32-C6 does not have |
| `ra`, `sp` | both `0x40857a40` — a stack address, not a code address |
| caller's return-address slot | garbage (`0x2d0f`) |

The chain on the stack is `esp_matter_chip_init_task` →
`CommonCaseDeviceServerInitParams::InitializeStaticResourcesBeforeServerInit`
→ `SimpleSubscriptionResumptionStorage::Init`.

**Reading:** the CPU did not fault on a memory access — it *jumped* to
garbage and tried to execute it. The register frame shows why: the return
address of the running function is a stack address, and the return address
that should have been pushed by the call is garbage. **The @CHIP task's stack
was overwritten before the call**, and the corrupted return address sent the
CPU into the middle of unrelated bytes.

What is *not* the cause: a stack overflow (560 B of 8192 B used), the
subscription-resumption storage itself (the crash is in its prologue, before
any of its work), and the KVS delegate (its vtable pointer is written by the
constructor of `defaultInitParams`, which the disassembly shows running
before the call). The dump's `mepc`/`mtval` pair is not self-consistent
(`mepc` points at a valid `sw ra,76(sp)`), so the trap frame was probably
written across two consecutive exceptions — the first one being the real
fault, the second one (illegal instruction) the panic handler taking while
it was already dying.

**Where it points:** the corruption happens in the CHIP init path, right
after the Border Router's mDNS/DNS-SD comes up — the same overlap the code
comment in `main.cpp` describes ("the router brings its DNS-SD/SRP
reflection up while the Matter stack is registering its own commissionable
service in the same mDNS daemon"). Waiting for `g_br_started` delayed the
crash but did not remove it.

**State after the analysis:** the chip is stable (the NVS was erased in the
meantime — boot_id restarted at 1 — and with a clean NVS the crash does not
reproduce; it did once more, right after the commissioning). The dump is
kept at `firmware/thread-c6/coredump.bin` (gitignored) and
`scripts/coredump-inspect.py` reads it without the esp-matter image.

### Blink (identify) a Matter device — built, not yet verified on hardware

The Zigbee side has it: `identify <id>` on the brain's console (and
`identify {entity}` in the app) sends a chip-meta COMMAND to the coordinator,
which sends the ZCL Identify command — the plug blinks for 10 s. A Matter
device has the same idea: the **Identify cluster (0x0003)**, whose `Identify`
command (0x00) carries `IdentifyTime` (u16, seconds) and makes the device
identify itself (a LED blinks, the display shows something).

What is built:

1. **The route follows the owner of the entity.** `device_meta()` takes the
   Matter chip as well; `identify` on an entity of chip 0x03 does not go to the
   Zigbee meta but to `matter_bridge::identify()` (`main.cpp`, the `identify`
   op). `unpair` on the same chip goes to `matter_bridge::unpair()` (see
   "Removing a Matter device" below).
2. **The CHIP call.** `core/matter_entity.hpp::to_matter_identify()` builds the
   invoke: `SendKind::kInvoke`, cluster 0x0003, command 0x00, one field
   `IdentifyTime` (u16). The cluster is enabled in the Matter build
   (`SUPPORT_IDENTIFY_CLUSTER` is in the KEEP list of
   `scripts/gen-cluster-exclusions.py`).
3. **Which endpoint.** Identify is a **server** cluster on the device that
   blinks (Matter device types declare it `client="false" server="true"`), so
   the Descriptor read looks in the **ServerList** — and flags the endpoint
   while decoding the list, so a server list longer than the buffer cannot hide
   it. The endpoint may differ from the one the hub's entity maps to (a
   measurement endpoint); that is why the bridge remembers it per node.
   *(Fixed 15.11.2026: the first version looked in the ClientList, which made
   every device look like it had no Identify — `identify` answered
   `unsupported` and nothing blinked.)*
4. **The app.** The sheet offers "Blink" for a Zigbee device and for a Matter
   one; the hub answers with a real result: `unsupported` when the device has
   no Identify cluster, `busy` when the commissioner is occupied.
5. **The event.** An identify writes a `pairing` event, so the History tab
   shows "Tinfoil is blinking" — both the app path and the controller path
   (which the Zigbee one always did through the chip-meta COMMAND).
6. **Identify from Apple Home.** The Identify cluster is created by every device
   type the bridge builds (all of them declare it, `server="true"`), so a
   controller already sees it and its "Identify" already reached
   `identification_cb` — which returned `ESP_OK` and did nothing. Now it sends
   the new bus message **IDENTIFY (0x64, chip→brain, `header.entity_id` = the
   entity, payload = IdentifyTime in seconds)**;
   `firmware/thread-c6/main/matter_bridge.cpp::identify_endpoint()` finds the
   entity behind the endpoint through the app_bridge table (the same
   `keystone::BridgedDevice::addr()` the STATE/COMMAND paths use) and the brain
   routes it by the entity's owner — the rule COMMAND forwarding already uses.
   The hub's own root endpoint is not a bridged device: nothing to blink, so it
   is only logged (the C6's LED is not driven from the identify yet).

Still missing:

- **Verified on hardware.** Neither path has been tried on a real setup since
  the ServerList fix: the invoke has never reached the TIMMERFLOTTE, and Apple
  Home's Identify has never sent an IDENTIFY frame. The first thing to try after
  a flash is `identify <id>` in the console, `Blink` in the app, and the
  accessory's "Identify" in Apple Home.
- **Removing a Matter device.** Built (16.11.2026), not yet verified on
  hardware: `matter_bridge::unpair()` takes the node out of the fabric and
  undeclares its entities. See the section below.
- **Identifying the hub itself.** Apple Home can also identify the bridge
  accessory (the root endpoint); the C6 has a WS2812 on GPIO 8 and `status_led`
  knows how to drive it, so blinking it for the IdentifyTime would close the
  last hole. Not built.

### Removing a Matter device (16.11.2026, built — not yet on hardware)

The app's **Remove device** used to be Zigbee-only: a Matter device belongs to
the fabric the hub's own commissioner holds, and the hub could not drop one
from it. It can now.

**The route.** `device_meta()` (`core/app_requests.hpp`) accepts `unpair` for a
Matter entity as well (it used to answer `bad_args` for everything but
Identify) and names the Matter chip (0x03) in the answer. The app op and the
console's `unpair` then call `matter_bridge::unpair()` instead of sending a
chip-meta COMMAND.

**What the bridge does** (`firmware/brain-s3/main/matter_bridge.cpp`):

1. The worker finds the node that owns the entity and publishes an
   **UNDECLARE** for every entity of that node — into the hub bus (the core
   forgets them: `RadioCoordinator` now handles an incoming UNDECLARE and drops
   exactly that entity, and only when the chip that says so owns it) and into
   the mirror (thread-c6 removes the bridged endpoint, so Apple Home does not
   keep a ghost accessory).
2. The node is forgotten: the slot is cleared and the NVS table is saved, so a
   reboot does not bring it back.
3. Under the CHIP stack lock the worker calls
   `DeviceCommissioner::UnpairDevice(node_id)` — the SDK's
   `AutoCurrentFabricRemover` sends RemoveFabric and drops the session. It is
   asynchronous and its errors are only logged: the hub's own state is already
   clean, and a device that is offline or factory reset must still leave the
   hub and the app.

**The hub's memory.** Matter entity ids (0x03xx) are handed to the next node
that joins, so the desired values, the name and the room of the removed device
are cleaned and persisted right away (`forget_matter_entities()` in
`main.cpp`). Zigbee names are kept on purpose: a re-paired device gets its id
back and should get its name back too.

**The app.** `canRemoveDevice` now answers yes for a Matter device as well,
and the confirmation says "This will remove it from the hub and from Apple
Home." — true for both kinds of device.

Still missing: a run on real hardware (the TIMMERFLOTTE in the fabric).

### Удаление устройства перестало работать (06.12.2026; три дефекта, все на проводе)

Симптом: «Remove device» в приложении и `unpair` в консоли ничего не делают.
Zigbee-устройство удаляется (проверено на железе), Matter — нет. Причина не в
том, что «удаление не сделано», а в трёх местах, где путь к комиссионеру
разъехался с прошивкой:

1. **Консоль отказывалась.** `REQ_UNPAIR`/`REQ_IDENTIFY` отвечали «no Matter
   commissioner» / «this hub has no Matter commissioner» для сущности Matter-чипа
   (0x03). Это было верно, пока комиссионер жил в мозге; после переезда
   комиссионера на сопроцессор (`bece4b4`) отказ остался, хотя комиссионер
   есть — он на сопроцессоре, чип 0x03, и держит узел в фабрике. **Правка:**
   консоль маршрутизирует по chip-у сущности, ровно как путь приложения.

2. **Команда не доходила до комиссионера.** Мозг шлёт «unpair» как hubproto
   COMMAND (chip-meta: entity_id 0, тело `{0, 0, attr, arg_lo, arg_hi}`), но в
   `on_bus_message` сопроцессора **не было случая `MsgType::Command`** — кадр
   попадал в `default:` и молча исчезал. Комиссионер получал только
   `MatterPair` и `Declare`/`State`/`Undeclare`. **Правка:** добавлен случай
   `Command`: chip-meta → `commissioner::meta(attr, arg)`, обычная команда для
   сущности → `commissioner::command()`. В серверном образе (там нет CHIP-контроллера)
   вместо тишины — понятное сообщение в лог.

3. **Формат chip-meta был продублирован в двух местах** — мозг писал тело
   руками, сопроцессор читал руками, и «это chip-meta, а не команда для
   сущности» определялось по-разному. **Правка:** формат живёт в hubproto
   (`encode_chip_meta` / `is_chip_meta` / `decode_chip_meta`, 3 хост-теста), и
   `core::app::kMeta*` — это теперь те же числа, а не копия.

**Что осталось (не сделано):** комиссионер живёт во **втором OTA-слоте**
сопроцессора, а серверный образ (тот, что работает) — в первом. Пока
сопроцессор не переключится в образ комиссионера, Matter-удаление не
заработает: в серверном образе нет CHIP-контроллера, который держит узел в
фабрике. Механизм слота есть (`image_slots::switch_to_slot`), но **никто его не
вызывает** — раздел «Своп двух образов» в
[commissioner-swap.md](commissioner-swap.md) описывает задуманное, кода нет.
Это и есть причина, почему удаление Matter-устройства не работает «в принципе»,
а не из-за маршрутизации.

### A Matter sensor that vanished from the app (01.12.2026, built — not yet on hardware)

A temperature sensor was in the hub and in the app, and then it was gone — with
nothing rewritten, no work in progress. The NVS was never the culprit: the
co-processor's `bridge:` namespace still held the bridged endpoint
(`b/epida` → endpoint 2, `b/2/pi` → device type `0x00300100`, `b/2/da` →
`BridgedAddr{chip 0x01, entity 0x0100}`). The record was there; the *hub* had
forgotten the entity.

**How it went wrong.** Three things lined up:

1. **`RadioCoordinator` clears a chip on every declaration cycle** (a HELLO, or
   a boot_id change — `core/include/core/radio_coordinator.hpp`). That is the
   resync primitive of SPEC §4.4: the chip lost everything it had in RAM, so
   its old declarations are dropped and it is asked again. The Matter pseudo-chip
   (0x03) is answered by `matter_bridge::republish()` — but that only re-declares
   the nodes the bridge *still holds*, and a node whose descriptor read had
   failed was dropped from that table entirely.
2. **A failed read destroyed the node.** `handle_power_source()` called
   `forget_slot()` whenever the plan came out empty — in the *restore* path as
   well as in the commissioning path. `forget_slot()` wipes the slot **and saves
   the NVS table**, so the node was gone for good: nothing would ever declare it
   again, and it could not come back even if the device answered the next
   second.
3. **Nobody told the app.** `core::app::encode_entity_removed()` existed and the
   app handled `{"type":"entity","op":"remove"}` — but the brain never called
   it. A removal reached the client only through a full snapshot.

**The fix.**

- *The node is kept.* A device that has **just joined** may be released (the
  person removes it from the app); a node that **was already there** worked
  before, so one empty read must not throw it away. The decision is a pure
  function in the core — `core::matter::verdict_for()` — so it is host-tested.
- *The last known entity list is kept.* The bridge remembers the entity list
  that worked (`known_entities`) and persists it in NVS (the `matter/ents` blob,
  next to `matter/nodes`). A republish declares that list, so a device that is
  asleep at the moment the hub restarts is still in the app — and its values
  resume as soon as it reports them.
- *A failed read is not repeated in a loop.* `handle_descriptor(false)` used to
  leave the slot `!modelled`, so `start_next_restore()` took the very same slot
  again and again — an endless loop that kept the worker busy and stopped the
  other nodes from being read. The slot is now marked "do not read again for
  now", and the next declaration cycle reads it again.
- *The app hears about a removal.* `RadioCoordinator` grew an `on_removed()`
  callback: it reports the entity ids it dropped, the brain queues them, and the
  main loop sends `{"type":"entity","op":"remove"}` to the clients. A device
  that really left now leaves the screen instead of sitting there with its last
  value.

The device that really left is still removed explicitly (the app's **Remove
device**), not by a failed read — that is the one path that must stay loud.

### The image had to fit again: the removal's 6 KB (16.11.2026)

Taking a device out of the fabric needs one thing the hub did not have before:
`DeviceCommissioner::UnpairDevice()` — the SDK's `AutoCurrentFabricRemover`,
which sends RemoveFabric to the device and drops the session. It is a small
call, and the code it drags in (`CurrentFabricRemover`) was in the image
already — but the call itself plus the new code around it grew the brain's
image by ~6.4 KB, and the app partition of the S3-Zero is 1.875 MB with the
Matter controller in it: **the image stopped fitting by 3.9 KB** (0x1F0F60 in
a 0x1F0000 slot).

Three things brought it back, in the order they were found:

1. **Only the clusters the commissioner needs** (`scripts/matter-patches.py`,
   patch 7). CHIP's generated `cluster-objects.cpp` includes the
   implementation of *every* cluster in the Matter spec; the hub is a
   commissioner and serves no cluster of its own. The patch drops the
   `#include` lines of the ~110 clusters nobody here talks to (the header keeps
   every declaration, so the code still compiles and the linker drops what was
   never used): `cluster-objects.cpp.o` went from 244 KB to 76 KB.
2. **The common CA bundle** (`sdkconfig.defaults.matter`). The full Mozilla
   root store is 69 KB of flash; the "common" subset — the roots that actually
   sign the certificates a hub meets — is half the size with ~99% coverage.
3. **Less code and fewer strings in the removal itself**: one log line instead
   of four, one lookup helper instead of a copy of the slot search.

The lesson from the flash map (`scripts/flash-breakdown.py`): the image's
segments are padded, so a few hundred bytes of code can cost a whole 4 KB
block — worth measuring the map before hunting for bigger savings.

### The Matter devices are inside the hub (15.11.2026, verified)

The last piece of the F2 architecture: a device the hub itself commissioned
(the IKEA TIMMERFLOTTE) is not a separate accessory in Apple Home — it is a
bridged endpoint **inside** the hub, next to the Zigbee plug.

On the hardware, after a brain restart:

```
matter_bridge: restoring Matter node 0x0000000000001234 in slot 0
brain-s3: chip 0x01 (zigbee) declared; registry has 3 entities
brain-s3: chip 0x02 (thread) declared; registry has 3 entities
matter_bridge: node 0x0000000000001234 -> 1 entities, first 0x0300
matter_bridge: node 0x0000000000000002 is the hub's own Matter bridge: its parts mirror the registry entities, nothing to model
```

The brain's registry holds it (`0x0300 (office Tinfoil) sensor chip3: battery=15
temperature=240 humidity=588`), and the co-processor's bridge holds the matching
endpoint:

```
matter_bridge:   bridge slot 0: endpoint 2 -> device entity 0x0100
matter_bridge:   bridge slot 1: endpoint 3 -> device entity 0x0300
matter_bridge: bridge table: 2 of 20 slots used
```

**Two things had to be fixed to get there** (both were silent — nothing in the
log said "this went wrong"):

1. **The pseudo-chip now announces itself.** The core learns a chip from its
   first message and starts a declaration cycle (a QUERY); the DECLARE that
   arrives in the same breath is **dropped**. So the Matter entities appeared
   only after the round trip — and a reader who looked at the registry right
   after the "node ... -> N entities" line saw a device that was not there yet.
   The pseudo-chip (0x03) now sends a **HELLO** before its first DECLARE, like
   every real chip does: announce, then declare. (The behaviour itself is
   host-tested in `core/test/test_radio_coordinator.cpp`: "the first DECLARE of
   an unknown chip is dropped" and "a chip that announces itself with HELLO
   keeps its DECLARE".)
2. **The DECLARE buffer was one byte too small.** The firmware sized it as
   `3 + attrs * 3`, but the wire format is `4 + attrs * 3` (entity id, device
   type, attribute count, then three bytes per attribute). With eight
   attributes the encoder refused the buffer and the DECLARE was dropped
   *without a word* — the "node ... -> N entities" line was printed anyway,
   right after the failed publish. The size now comes from
   `hubproto::declare_size()`, and a failed encode is logged.

**Reading the log correctly:** `bridge table: N of 20 slots used` is printed
when the bridge comes up — a snapshot of what was in NVS *at that moment*. A
device that joins later is not in that line; the line that says so is
`bridged: entity 0x0300 (chip 0x03) -> Matter endpoint 3`.

**Tools:** `scripts/flash-thread-c6-matter.sh --brain-reset` resets the brain
(DTR low — the S3 wires it to EN) and follows the boot log; the port is looked
up by MAC again, because the USB device re-enumerates.

### Commissioning the hub's own accessory (14.11.2026, verified)

The brain's custom attestation trust store held only the IKEA PAA (it was
built for a sensor), while the hub's own accessory runs on the **test DAC**
(vendor 0xFFF1 / product 0x8000), so the commissioning died at
`AttestationVerification` with `CHIP_ERROR_FAILED_DEVICE_ATTESTATION`. The
store is now a table of three roots (IKEA PAA G1 + the two Chip-Test ones,
`firmware/brain-s3/main/matter_paa.cpp`).

With that, the on-network commissioning of the accessory (which has no BLE
of its own — the brain finds it over mDNS and hands it the setup code) goes
through the whole chain:

```
chip[SC]: Received Sigma2 msg
chip[SC]: Success status report received. Session was established
chip[CTL]: Received CommissioningComplete response, errorCode=0
pairing_command: Commissioning success with node B9208C6B9B867EED-2
```

Console: `matter_pair <node_id> <setup-code>` on the brain — the test DAC's
manual code is `34970112332`. The operational session then runs over the
Thread network through the border router (the CASE exchange goes to the
BR's link-local, `fe80::aeeb:e6ff:feda:fc08%st1`).



The Matter build is the same app with an overlay,
`firmware/thread-c6/sdkconfig.defaults.matter`, applied by
`scripts/matter-build.sh thread-c6`. Four of those settings are not
obvious and each one cost a build:

- `CONFIG_ENABLE_ROUTE_HOOK=n` — CHIP's route hook and the OpenThread
  Border Router's define the same two lwIP hooks; with both in the link
  the ELF fails with "multiple definition". esp-matter's own Border Router
  example sets the same thing.
- `CONFIG_THREAD_NETWORK_COMMISSIONING_DRIVER=n` — with both the Thread
  and the Wi-Fi network commissioning drivers on, their endpoint ids
  default to the same value, and esp-matter's init callback creates the
  Network Commissioning cluster twice → `VerifyOrDie` → panic on every
  boot. This chip *is* the Thread network, so it needs no Thread driver.
- `CONFIG_OPENTHREAD_SRP_CLIENT=n` — CHIP advertises over Thread SRP when
  the SRP client is on, but the SRP *server* belongs to the Border Router
  and already owns the domain: "domain name or RRset is duplicated", and
  the commissionable node was never advertised.
- `CONFIG_LWIP_IPV6_NUM_ADDRESSES=12` — IDF's OpenThread lwIP netif does
  not compile with fewer.

Plus the two project-wide ones: the overlay has to be passed as
`-DSDKCONFIG_DEFAULTS=` (IDF applies defaults only when it *creates*
`sdkconfig`, and a stale `CMakeCache` silently ignores the env var), and
the image is built `-Os` (the CHIP library follows the `is_debug` GN
argument, which esp-matter maps to
`CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_DISABLE`).

**Open:** a rare race at the Border Router's start — `Load access fault`
right after "Border Router is up", after which the watchdog resets the
chip (the panic handler cannot even print its dump). It did not recur in
280 s of watching and the chip then stayed up for 23 minutes, but it is
not fixed yet.

Two things were learned on the way to it:

- **A crash dump in flash needs the *binary* format.** The panic handler
  writes with the interrupts off, and the task watchdog is fed by the idle
  task — so the ELF dump (64 KB) tripped the watchdog in the middle of the
  write, and the chip reset with a half-written (in fact empty) dump and a
  dead console. The binary dump is small enough to land before the
  watchdog does.
- **The chip crash-loops are not harmless.** The chip's own recovery rule
  ("boot_id > 50 ⇒ erase NVS") fired during one of those loops, and with
  the NVS went the Thread dataset and the network's identity (PAN id,
  keys, mesh-local, OMR prefix) — the network was re-formed from scratch
  and everything commissioned into it was orphaned. The stability of the
  Matter build is therefore a correctness issue, not a cosmetic one.

**The fix under test:** the Matter stack must not start while the Border
Router is still coming up. Both used to wait for the same Wi-Fi IP and
then start in the same second; the router brings up its DNS-SD/SRP
reflection while the Matter stack registers its own commissionable service
in the same mDNS daemon, and the two collide. `main.cpp` now waits for
the router's `g_br_started` flag (up to 15 s) before calling
`matter_accessory_start()`.


Non-goals / known limits:

- The hub's fabric is not visible to Apple Home even then — fabrics are
  intentionally isolated. Home sees the hub and its bridged endpoints,
  not the nodes behind them.
- OTA of bridged devices stays invisible to Home (§ 9 above).
- `matter_share` from the previous task is still useful: an administrator
  who wants a Matter device directly in Home (not through the hub) can
  skip the bridge and multi-admin it. The bridge is the default path, not
  the only one.

Status: **Stage A done** (14.11.2026, hardware): the accessory and the
Border Router run together on the C6, the image fits the slot, and the RAM
budget holds with room to spare. Stage B (bridged endpoints) is next.

## Grand order-of-work (rough)

1. ✅ OpenThread up (Thread network formed on C6#2, FTD).
2. ✅ esp-matter integrated, one Matter On/Off endpoint on C6#2, Apple Home
   commissions it over BLE + Thread.
3. ✅ Bridge down-path: Matter On/Off write → COMMAND over UART → real IKEA
   plug switches → CmdAck. (`brain-s3::on_bus_forward` at the ChipRouter.)
4. ✅ Bridge up-path: STATE from Zigbee → mirrored on the Matter attribute →
   Apple Home reflects the new state (same forward).
5. ✅ **Matter Bridge** (aggregator endpoint 0x000E + dynamic bridged
   endpoints via `app_bridge_*`) — one endpoint per registry entity,
   persisted in NVS so Apple Home never loses devices across reboots.
   Trigger: brain re-plays every known DECLARE to chip 0x02 the moment
   `RadioCoordinator` marks Matter ready, so Bridge can build endpoints
   for entities it wasn't around for the first time.
5a. ✅ **EPM cluster** (0x0090, ActivePower) on bridged endpoints that declare
    `power_w(0x13)` — `attribute::update` with nullable int64 milliwatts
    (Stage 2c). Hardware-verified: INSPELNING → STATE(power_w) → Matter
    ActivePower attribute.
5b. ✅ **EEM cluster** (0x0091, CumulativeEnergyImported) on bridged endpoints
    that declare `energy_wh(0x14)` — `NotifyCumulativeEnergyMeasured()` with
    int64 milliwatt-hours (Stage 2e). Cluster confirmed on hardware; full
    STATE path triggers after ≥1 Wh accumulation.
6. Additional Matter device types matching the Zigbee ones as they come
   online. Switch → On/Off Plug-in Unit is wired (`core/matter_plan.hpp`);
   adding dimmable_light, color_control, occupancy_sensor, etc. is a lookup
   table + a few extra clusters in `create_bridged_clusters()`.
6a. 🟡 Blink (identify) a Matter device — the Identify cluster (0x0003) invoke
   is built and routed by the owner of the entity (see "Blink (identify) a
   Matter device" above), and the Descriptor read now looks for Identify in
   the **ServerList** (fixed 15.11.2026 — it was looking in the ClientList and
   never found it). Identify *from* Apple Home now travels back to the brain as
   bus message **0x64 IDENTIFY** (`identification_cb` →
   `matter_bridge::identify_endpoint()`; see "Blink (identify) a Matter device"
   above). Not verified on hardware.
7. NVS-restore limitation: EEM/EPM clusters are only added on fresh endpoint
   creation (`g_pending_has_metering/energy` flags set before
   `app_bridge_create_new_device()`). NVS-restored endpoints get only
   `on_off_light` clusters — workaround: erase NVS to force fresh creation.
   Fix: pass cluster flags through NVS or reconstruct from DECLARE at
   bridge init.
8. Multi-fabric + polish (removing test-DAC warning, DAC certification,
   Matter OTA).

Steps 1–5b done on `main`, hardware-verified end-to-end with an IKEA
INSPELNING plug: Apple Home talks to a bridged endpoint via Thread → C6#2 →
UART → brain → Zigbee → plug flips; EPM ActivePower confirmed; EEM cluster
created and confirmed (energy_wh flow active after ≥1 Wh).

## Known blockers

Both routes we tried on 2026-09-28 dead-ended in different upstream places,
not in our code. Recording the details so the next attempt starts from what
we've already learned instead of the same rakes.

### Route 1: keep IDF 5.5.5 + esp-matter release/v1.5–v1.6

Fails at **the CHIP subtree vs GCC 14**. IDF 5.5.5 ships the riscv toolchain
`esp-14.2.0_20260121` (GCC 14). Compiling CHIP's `src/app/data-model/Nullable.h`
line 116 fails with `no match for 'operator=='` on
`std::optional<chip::app::Clusters::ClosureControl::GenericOverallCurrentState>`
(and sibling `GenericOverallTargetState`). GCC 14 tightened `operator==` name
lookup and requires `T` to be EqualityComparable at template instantiation,
which the ClusterAdvertisement-generated `GenericOverall*State` structs are
not. `esp-matter/main` HEAD has the same code; the upstream connectedhomeip
`master` also has it — so this needs a fix at the CHIP level. Options:
- Wait for CHIP to add SFINAE / concept guards on `Nullable::operator==`, or
  for the generated `GenericOverallState` structs to declare their own
  `operator==`.
- Patch the local managed component after every install — brittle.
- Downgrade the toolchain (see route 2).

### Route 2: downgrade to IDF 5.2.3 + esp-matter release/v1.3

Fails elsewhere, worse. The 5.2.3 install itself works (esp-13.2.0 riscv,
GCC 13.2 — no CHIP `operator==` issue), but three layered problems show up
in sequence:
1. **`check_python_dependencies.py` in IDF 5.2 mis-handles modern PyPI
   metadata (Metadata-Version 2.4).** Fresh `install.sh` populates a Python
   venv where the packages themselves are correct (they satisfy their own
   `Requires-Dist`), but the checker walks all installed packages, mis-reads
   `ruamel.yaml`'s 2.4 metadata and repeatedly reports a different unmet
   requirement each `export.sh` run (`cryptography`, `pyparsing`,
   `setuptools>=64`, `esp-idf-kconfig`, `construct`, …). Workaround
   discovered: `sys.exit(0)` at the top of `tools/check_python_dependencies.py`
   — makes `export.sh` succeed. Still needed on every fresh install.
2. **The managed component `espressif/esp_matter ~1.3.1` doesn't compile**
   against IDF 5.2.3's headers: `src/app/ClusterStateCache.cpp` has
   forward-declaration mismatches and undeclared identifiers
   (`ClusterStateCache`, `mRequestPathSet`, `mLastReportDataPath`, …). Pin
   to `==1.3.0` gets past this.
3. **`espressif/esp_insights` (dep of esp_matter 1.3.0)** then fails to
   build against IDF 5.2.3 — `esp_insights_cbor_encoder.c` refers to
   `SHA_SIZE` (undeclared) and `rtc_store_non_critical_data_hdr_t::dg` (no
   such member). Fixing this would need pinning esp_insights, patching it,
   or disabling insights via sdkconfig — worth trying next time.

### Route 3: Docker build image (chosen)

Verified working on 2026-09-28. Image
`espressif/esp-matter:release-v1.6_idf_v5.5.5` (5.29 GB compressed) has the
whole toolchain preassembled: IDF at `/opt/espressif/esp-idf`, esp-matter at
`/opt/espressif/esp-matter`, the tested Python venv, and — crucially — the
riscv toolchain version esp-matter was validated against, so the CHIP
`Nullable.h`/GCC-14 breakage from route 1 does not reproduce. Reference build
inside the container:

```
docker run --rm espressif/esp-matter:release-v1.6_idf_v5.5.5 bash -lc \
  'cd $ESP_MATTER_PATH/examples/light && idf.py set-target esp32c6 && idf.py build'
```

produces `light.elf` + `light.bin` (1.85 MB, 6% headroom in the 1.92 MB OTA
slot). Working recipe going forward: keep source in this repo, invoke the
container with the project bind-mounted (`-v $PWD:/project`) — code stays under
version control, only the toolchain is containerized. Local flashing still uses
host esptool over USB.

Cost: ~5.3 GB image + ~2-3 GB per build workspace. Requires ~15 GB free disk
before pulling.

### Practical read

Route 3 (Docker) is now the primary Matter build path for this repo. Route 1
(local IDF 5.5.5) remains a "watch this space" — once esp-matter publishes a
release that fixes the CHIP `Nullable.h` operator== issue against GCC 14, we
can drop the container. Route 2 (IDF 5.2.3 downgrade) is a dead end and worth
keeping only as a warning.

### Flash size

Independent of the toolchain, **4 MB flash is tight for Matter + OpenThread +
BLE + our UART bridge**. `managed_component_light`'s partition table is two
1.92 MB OTA slots + `esp_secure_cert` + `fctry` — right at 4 MB. To fit we'd
have to drop `ota_1` (lose Matter OTA rollback) and possibly ratchet the
factory partition. Something to size once one of the above routes is
unblocked.

### The last step of the commissioning: the CASE session (07.12.2026)

**Комиссионинг на C6 доходит до конца — кроме последнего шага.** Проверено на
железе с IKEA TIMMERFLOTTE: `Device Discriminator match` → `PASE session
establishment success` → `AttestationVerification` ✓ → `GenerateNOCChain` ✓ →
`SendNOC` ✓ → `ThreadNetworkSetup` ✓ → `ThreadNetworkEnable` ✓, и датчик
**вступает в Thread-сеть** (`children=1` у лидера).

Последний шаг CHIP'а — `FindOperationalForStayActive` — падает **мгновенно**
(без ожидания) с `CHIP:0x00000003` (`CHIP_ERROR_NO_CONNECTION`): CHIP даже не
начинает handshake.

**Где CHIP ищет адрес.** В CHIP операционный адрес узла резолвится через
**обычный mDNS** в домене `.local`:
`Resolver_ImplMinimalMdns.cpp` собирает имя
`<node-id>._matter._tcp.local` (`kLocalDomain` = `.local`). Это **не** Thread-SRP
внутри mesh — это LAN-mDNS.

**Кто публикует запись устройства.** Запись `<node-id>._matter._tcp.local`
появляется в `.local` только если её опубликовал **SRP-сервер**, а SRP-сервер
в Thread — это **Border Router** (он же держит OMR-домен). В образе
комиссионера **BR вырезан** (`CONFIG_OPENTHREAD_BORDER_ROUTER=n`, Wi-Fi тоже
нет — BR без backbone не поднять) ⇒
- SRP-сервера в сети нет ⇒ устройство не публикует себя;
- у комиссионера нет Wi-Fi-интерфейса ⇒ нечем резолвить даже если бы запись была.

Проверка на стенде:
```
# в образе комиссионера у чипа только mesh-local и link-local, SRP/OMR-адреса нет:
ot netif:         2 address(es)
  fe80:0:0:0:80c2:8eb:ada9:4032
  fda6:447:3582:7fd3:e25f:ee52:da1b:abf0
```

**И вторая половина проблемы — даже в серверном образе BR не отвечает на mDNS.**
Проверено с LAN multicast-запросом: `keystone-br._meshcop._tcp.local` не
получает ответа от `192.168.0.201` (наш BR), а `_matter._tcp.local` нашего
аксессуара и датчика в LAN нет вообще. При этом сам чип mDNS поднимает и
hostname ставит:
```
thread-c6: mDNS is up
thread-c6: mDNS hostname is 'keystone-br'
thread-c6: Border Router is up (SRP server + DNS-SD + border routing)
```
То есть **отражение SRP-записей Thread-устройств в LAN не работает** — а
именно оно и нужно, чтобы CHIP-комиссионер нашёл устройство. Это отдельный
дефект (или следствие того, что BR не смог отправить RS: `Failed to send RS
1/3` — «Failed to send ND6 message»).

**Что нужно (варианты).**
- **Починить отражение SRP→LAN в BR.** Это нужно в любом случае: без него
  CHIP-комиссионер не найдёт устройство, даже если у него будет Wi-Fi. Точка
  отказа видна в логе BR (`Failed to send RS 1/3`, `Failed to send ND6
  message`) — сначала это, потом остальное.
- **Дать комиссионеру резолвить адрес через Thread-SRP напрямую** (вместо
  `.local` по LAN): для этого нужен **SRP-клиент** в образе комиссионера
  (`CONFIG_OPENTHREAD_SRP_CLIENT=y` — сейчас `n`) **и** запрос к SRP-серверу в
  сети. Но SRP-сервер — это BR, а он в момент комиссионинга выключен ⇒ нужен
  **второй** SRP-сервер в сети (внешний BR) либо оставить BR включённым.
- **Передать адрес заранее.** `pairing_ble_thread()` принимает только PIN и
  дискриминатор — адреса он не берёт, так что это требует патча esp-matter:
  взять operational-адрес из SRP-базы BR (она в доме есть) и передать его
  комиссионеру по UART от мозга, а CHIP'у — через `PeerAddress::UDP(...)`,
  как это уже сделано для Wi-Fi-варианта (`pairing_code` с `nodeData.ipAddress`).

**Побочно:** даже без CASE устройство **уже в нашей Thread-сети** — то есть
оно занимает эфир и участвует в маршрутизации. «Устройство добавлено» — почти
правда: сеть есть, а операционного доступа (прочитать с датчика температуру)
пока нет. Пока CASE не работает, хаб не сможет читать с датчика температуру.

### Разбор отражения SRP→LAN: где именно оно ломается (08.12.2026)

Разбор сделан по **исходникам и по железу**, а не по догадкам. Механизм
отражения в ESP-IDF такой:

```
Thread-устройство                наш чип (thread-c6)                     LAN
─────────────────                ────────────────────                    ───
регистрирует _matter._tcp  ──►  SRP-сервер OpenThread
в Thread-SRP                          │
                                     │ otSrpServerSetServiceUpdateHandler
                                     ▼
                              handle_service_update()   (esp_openthread_srp_server.c)
                                     │
                                     │ mdns_service_add_for_host(instance,
                                     │      "_matter", "_tcp", hostname, port, txt)
                                     ▼
                              espressif/mdns — отвечает на 224.0.0.251:5353
```

То есть **код отражения в IDF есть и он наш** — от нас зависит, чтобы он
сработал. Что показал стенд:

**1. Ответчика mDNS в LAN нет вообще.** Мультикаст-запрос с LAN
(`_matter._tcp.local`, `_meshcop._tcp.local`, `keystone-br.local`) не даёт от
нашего BR (`192.168.0.201`) **ни одного ответа**. На этом же чипе работает и
Matter-аксессуар CHIP, он тоже публикует `_matter._tcp` — и его в LAN тоже
нет. Два независимых публикатора, оба не видны ⇒ дело **не** в SRP, а в самом
ответчике mDNS.

**2. Счётчики Border Router'а показывают, что RS не уходит.**

```
br ra: tx_ok=0 tx_fail=0  rs: rx=0 tx_ok=0 tx_fail=1  ra_rx=1
omr in netdata:    NO (the LAN cannot route into the mesh)
```

`Failed to send ND6 message` ⇒ `Failed to send RS 1/3`. Разбор исходников
показывает путь: `RxRaTracker::RsSender::SendRs()` → `InfraIf::Send()` →
`esp_openthread_nd6.c` → `icmp6_raw_send()` → `infra_if_raw_send_task()` →
`raw_sendto()` **на backbone-netif'е**. `raw_sendto()` возвращает ошибку, когда
lwIP не может выбрать адрес источника для `ff02::2`.

**3. Найден дефект в конфиге mDNS — `CONFIG_MDNS_MAX_INTERFACES=2` при трёх
включённых `CONFIG_MDNS_PREDEF_NETIF_{STA,AP,ETH}=y`.** Таблица компонента
объявлена так:

```c
static mdns_interfaces_t s_esp_netifs[MDNS_MAX_INTERFACES] = {
    { .predefined = true, .netif = NULL, .predef_if = MDNS_IF_STA, ... },
    { .predefined = true, .netif = NULL, .predef_if = MDNS_IF_AP,  ... },
    { .predefined = true, .netif = NULL, .predef_if = MDNS_IF_ETH, ... },
};
```

Три инициализатора в массив из **двух** элементов ⇒ запись за пределы массива,
и содержимое таблицы — мусор. У чипа нет Ethernet и нет точки доступа, так
что честная настройка — одна подынтерфейсная запись (Wi-Fi STA) и один слот.
**Починено:** `CONFIG_MDNS_MAX_INTERFACES=1`, `PREDEF_NETIF_AP` и
`PREDEF_NETIF_ETH` выключены.

**4. Ошибка, которую я выдвинул и снял: «второй `mdns_init()` ломает CHIP».**
`mdns_init()` **идемпотентен** (`if (mdns_priv_is_server_init()) return ESP_OK;`),
так что CHIP's `EspDnssdInit()` получает `ESP_OK` и его DNS-SD в порядке.
Гипотеза была неверной — проверено по исходнику, а не оставлено на веру.

**5. Порядок событий тоже подозрителен, но не доказан.** `IP_EVENT_STA_GOT_IP`
приходит на 1.2 с **раньше** `mdns_init()` (на 1.3 с), а обработчик
`handle_system_event_for_preset()` начинает с
`if (!mdns_priv_is_server_init()) return;` — то есть событие, случившееся до
`mdns_init()`, теряется. Спасает только то, что `mdns_priv_netif_init()` сам
находит STA-netif с готовым адресом и включает PCB.

**Диагностика на стенде.** Чтобы отличить «ответчик не поднят» от «устройство
не зарегистрировалось», добавлена консольная команда `mdns`
(`firmware/thread-c6/main/mdns_probe.cpp`): она печатает состояние ответчика
(поднят ли, какие сервисы в нём, и разрешается ли собственное имя — это
проверка «ответчик вообще в эфире») и состояние SRP-сервера OpenThread
(зарегистрировал ли кто-нибудь хост и сервисы). Плюс включён
`CONFIG_MDNS_ENABLE_DEBUG_PRINTS`, чтобы сами mDNS-пакеты были видны в логе.

### Проблема B: ответчик mDNS не отвечает — причина и починка (08.12.2026)

#### Продолжение: CASE-шаг, разбор по исходникам CHIP и OpenThread (09–10.12.2026)

Проблема B (ответчик mDNS в LAN) починена и **проверена на железе** — см.
ниже. Остался последний шаг комиссионинга — `FindOperationalForStayActive`,
то есть **CASE-сессия**. Его разбор:

**Как CHIP ищет операционный адрес** (по исходникам, не по догадкам):

```
AutoCommissioner: CommissioningStage::kFindOperationalForStayActive
  → CHIPDeviceController.cpp:3910  CASESessionMgr()->FindOrEstablishSession(...)
  → AddressResolve_DefaultImpl.cpp:201  Resolver::LookupNode()
  → Dnssd::Resolver::Instance().ResolveNodeId(peerId)
  → Resolver_ImplMinimalMdns.cpp
      имя: <node-id>._matter._tcp.local   (kOperationalServiceName + kLocalDomain)
      GlobalMinimalMdnsServer::Server().BroadcastUnicastQuery(packet, 5353)
```

Последняя строка — ключевая: запрос уходит **в сеть, через UDP-транспорт CHIP'а**,
и в образе комиссионера этот транспорт — **Thread**. Ответить может только
**DNS-SD сервер в сети**, а он — часть **SRP-сервера** OpenThread.

**Что было не так (четыре вещи, по порядку):**

1. **В образе комиссионера не было SRP-сервера.** `CONFIG_OPENTHREAD_BORDER_ROUTER=y`
   включает три разные вещи сразу: SRP-сервер, DNS-SD-сервер и border-routing.
   Образ комиссионера — без BR (нужен backbone, а Wi-Fi-стек ~0.7 МБ в слот
   1.875 МБ не влезает) ⇒ не было и серверов. **Внутри OpenThread эти вещи
   независимы**: SRP-сервер упоминает border-routing ровно в одном месте
   (режим авто-включения), DNS-SD-сервер — **вообще нигде**. ⇒ Свой заголовок
   конфигурации OpenThread (`main/esp_ot_config_commissioner.h`).

2. **SRP-сервер не стартовал сразу.** Он публикует свою запись в *network data*
   и поднимается, когда запись добавлена, — а network data непустого (не
   присоединённого) устройства не публикуется. ⇒ включать его **до** того, как
   поднялась Thread-роль.

3. **CHIP искал через платформенный mDNS, а не через свой.** Платформенный
   (espressif/mdns) работает по Wi-Fi, которого в образе комиссионера нет.
   ⇒ `CONFIG_USE_MINIMAL_MDNS=y`: собственный mDNS CHIP'а, который
   рассылает запрос через UDP-транспорт, то есть **в Thread**.

4. **Резолвер mDNS не был запущен вовсе.** Его поднимает Matter-*сервер*
   (`src/app/server/Server.cpp`: `Resolver::Init(DeviceLayer::UDPEndPointManager())`),
   а образа комиссионера у него нет. ⇒ запускать вручную.

   Тут две ловушки, обе стоили сборки:
   * **момент**: резолвер привязывает свой сокет на «ot»-netif'е, а адрес на
     нём появляется через ~10 мс после включения Thread-роли. Запущенный
     раньше, он привязывается к netif'у без адреса — и запрос уходит
     «в никуда» (`CHIP_ERROR_NO_ENDPOINT`, 0x46). ⇒ запускать по событию
     появления IPv6-адреса;
   * **локи**: создание UDP-эндпоинта идёт через lwIP и ждёт
     task-switching lock OpenThread — а колбэк OpenThread этот lock **держит**.
     ⇒ запускать из отдельной задачи, и **под локом CHIP** (иначе
     `assertChipStackLockedByCurrentThread()` и `abort()` — сам чип уходит в
     panic-reboot).

**Итог этих четырёх правок на железе:** ошибка сменилась с
`CHIP_ERROR_NO_CONNECTION` (0x03, мгновенно) на
`chip[DIS]: Lookup started for 84F4B979B124CAAE-0000000000001234` — то есть
**резолвер работает и ждёт ответа** (31 с, потом «Timeout waiting for mDNS
resolution»).

**Последнее препятствие — порт и интерфейс.** DNS-SD сервер OpenThread:

* слушает **UDP 53** (DNS-порт), а CHIP спрашивает на **UDP 5353** (mDNS-порт
  по RFC 6762) ⇒ вопрос уходил в никуда;
* привязан к **thread-internal** интерфейсу OpenThread — а такой сокет **не
  проходит через lwIP**, тогда как CHIP's mDNS живёт именно в lwIP ⇒ запрос
  и сервер были в **разных сегментах**.

⇒ патч OpenThread (через `scripts/matter-patches.py`, как положено):
`OPENTHREAD_CONFIG_DNSSD_SERVER_PORT = 5353` и
`OPENTHREAD_CONFIG_DNSSD_SERVER_BIND_UNSPECIFIED_NETIF = 1` — тогда сокет
сервера идёт через lwIP, тем же путём, что и запрос CHIP'а, и они встречаются.

**Грабли, на которые ушла большая часть времени:**

* **OpenThread собирается из IDF-копии** (`components/openthread/openthread/`),
  а не из копии в дереве esp-matter. Файлы идентичны (проверено `diff`), но
  патчить надо **первую** — патч esp-matter-копии молча ничего не делал.
* **`SocketIn` требует `(Instance&, Owner&)`** в конструкторе — «просто
  объявить ещё один сокет» не компилируется.
* **Лог OpenThread не печатается** на уровне INFO из этих файлов, хотя
  `CONFIG_OPENTHREAD_LOG_LEVEL=4`. Разбираться пришлось по строкам в
  объектном файле (`strings … | grep`) — и это сработало: патч в объекте
  означает, что код собран, а отсутствие сообщения означает, что **функция не
  вызывается**.
* **`otPlatLog` — weak-символ**, и `LogInfo`/`LogWarn` в OT-ядре вырезаются
  компилятором при низком `OPENTHREAD_CONFIG_LOG_LEVEL`.



**Коротко:** `CONFIG_MDNS_MAX_INTERFACES=2` при трёх включённых
`CONFIG_MDNS_PREDEF_NETIF_{STA,AP,ETH}` ⇒ инициализатор таблицы интерфейсов
писал **три** записи в массив из **двух** элементов. Ответчик в эфир не выходил
вовсе. После починки (`CONFIG_MDNS_MAX_INTERFACES=1`, `PREDEF_NETIF_AP` и
`PREDEF_NETIF_ETH` выключены) **BR отвечает на mDNS-запросы из LAN** — и
`_matter._tcp.local` в том числе, а это ровно то, что ищет CHIP-комиссионер.

**Доказательство на стенде** (запрос с ноутбука в LAN, `192.168.0.201` — наш
BR):

```
ANSWER from 192.168.0.201 len=358   ← PTR _meshcop._udp.local
ANSWER from 192.168.0.201 len=343   ← PTR _matterc._udp.local
ANSWER from 192.168.0.201 len=106   ← PTR _matter._tcp.local
```

**Как это было найдено.** Три грабли, на которые стоит потратить время:

1. **Мой первый тестовый запрос был неправильным.** Я собрал mDNS-пакет с
   14-байтовым заголовком (id + flags + пять счётчиков), а заголовок DNS —
   **12 байт** (`MDNS_HEAD_LEN` в `mdns_private.h`). Чип принимал такой пакет
   и печатал `Q: ... 0000 0008` — «имя не разобралось». **Выглядело как дефект
   чипа, а это был дефект теста.** Правильный заголовок:
   `struct.pack(">HHHHHH", 0, 0, 1, 0, 0, 0)` — 12 байт, qdcount=1.

2. **Ответчик mDNS отвечает только на *сервисные* запросы.** Запрос на
   собственное имя (`BA8A72D295ED0668.local`, тип A/AAAA) он **не отвечает
   никогда**. Причина — **баг в самом компоненте `espressif/mdns`**
   (`mdns_receive.c`, функция `is_ours()`):

   ```c
   if (mdns_utils_str_null_or_empty(name->service) && mdns_utils_str_null_or_empty(name->proto)) {
       if (!mdns_utils_str_null_or_empty(name->host)
               && !mdns_utils_str_null_or_empty(mdns_priv_get_global_hostname())   // ← !!
               && mdns_utils_hostname_is_ours(name->host)) {
           return true;
       }
   ```

   Условие требует, чтобы **глобальное имя хоста было пустым**, тогда как
   `mdns_utils_hostname_is_ours()` внутри проверяет ровно обратное — что оно
   **задано** и совпадает. Два взаимоисключающих требования ⇒ запрос на имя
   хоста не «наш» ⇒ ответа нет. Проверено и на **текущем** master
   `espressif/esp-protocols` — баг там до сих пор.

   **На задачу это не влияет:** CHIP ищет `<node-id>._matter._tcp.local`, а это
   *сервисный* запрос (PTR), и он проходит по другой ветке. Но «разрешить
   собственное имя» нельзя — отсюда и сообщение диагностики «own name does
   NOT resolve».

3. **Второй `mdns_init()` CHIP'а — не проблема.** Гипотеза «CHIP ломает mDNS
   вторым вызовом `mdns_init()`» **снята по исходнику**: `mdns_init()`
   идемпотентен (`if (mdns_priv_is_server_init()) return ESP_OK;`), так что
   CHIP's `EspDnssdInit()` получает `ESP_OK` и его DNS-SD в порядке. Выдвигать
   гипотезу — дёшево, проверять по исходнику — обязательно.

**Что осталось.** `Failed to send RS 1/3` / `Failed to send ND6 message` — это
отдельная вещь: BR не отправляет Router Solicitation, и **OMR-префикс не
попадает в network data** (`omr in netdata: NO`). Следствие: LAN не умеет
маршрутизировать в mesh ⇒ **CASE-сессия от мозга к устройству не дойдёт**, даже
когда адрес найден. Отдельная работа.

### Почему CASE не поднимается: адрес ищет тот, кого в сети нет (08.12.2026)

Разбор по исходникам CHIP и OpenThread (не по догадкам) дал **полную** картину
того, почему `FindOperationalForStayActive` падает с `CHIP_ERROR_NO_CONNECTION`.

**Как CHIP ищет операционный адрес.**

```
AutoCommissioner: CommissioningStage::kFindOperationalForStayActive
  → CHIPDeviceController.cpp:3910
      CASESessionMgr()->FindOrEstablishSession(scopedPeerId, ...)
  → AddressResolve_DefaultImpl.cpp:201  Resolver::LookupNode()
      Dnssd::Resolver::Instance().ResolveNodeId(peerId)
  → Resolver_ImplMinimalMdns.cpp
      имя: <node-id>._matter._tcp.local   (kOperationalServiceName + kLocalDomain)
      GlobalMinimalMdnsServer::Server().BroadcastUnicastQuery(packet, 5353)
```

Последняя строка — ключевая: запрос уходит **в сеть, через UDP-транспорт
CHIP'а**, а не в LAN. В образе комиссионера этот транспорт — **Thread**.

**Кто должен ответить.** Ответить может только **DNS-SD сервер в сети**, а в
Thread он — часть **SRP-сервера** OpenThread. То есть:

```
комиссионер (узел Thread)  ──mDNS: "<node-id>._matter._tcp.local"?──►  сеть
                                                              │
                                            нужен SRP/DNS-SD сервер
```

**А SRP-сервера в сети нет.** `CONFIG_OPENTHREAD_BORDER_ROUTER=y` включает
три разные вещи сразу (`openthread-core-esp32x-ftd-config.h`):

```c
#if CONFIG_OPENTHREAD_BORDER_ROUTER
  #define OPENTHREAD_CONFIG_BORDER_ROUTING_ENABLE 1
  #define OPENTHREAD_CONFIG_SRP_SERVER_ENABLE       1
  #define OPENTHREAD_CONFIG_DNSSD_SERVER_ENABLE      1
#endif
```

В образе комиссионера флаг снят (BR требует backbone, а Wi-Fi-стек ~0.7 МБ в
слот 1.875 МБ не влезает) ⇒ **нет ни SRP-сервера, ни DNS-SD-сервера** ⇒
запрос остаётся без ответа ⇒ `CHIP_ERROR_NO_CONNECTION` мгновенно.

**Внутри OpenThread эти три вещи независимы.** SRP-сервер упоминает
border-routing ровно в одном месте — режим авто-включения
(`core/net/srp_server.cpp`, `SetAutoEnableMode`), а DNS-SD-сервер не упоминает
его **вообще** (`grep BORDER_ROUTING src/core/net/dnssd_server.cpp` — пусто).
Значит SRP и DNS-SD серверы можно оставить **без BR**: без Wi-Fi, без border
routing, без OMR-префикса.

**Починка:** свой заголовок конфигурации OpenThread для образа комиссионера
(`main/esp_ot_config_commissioner.h`):

```c
#define OPENTHREAD_CONFIG_SRP_SERVER_ENABLE  1
#define OPENTHREAD_CONFIG_DNSSD_SERVER_ENABLE 1
```

(в серверном образе их определяет IDF — там `#ifndef`-guards, так что
определения не конфликтуют), и SRP-сервер поднимается вручную
(`otSrpServerSetEnabled(ot, true)`) — в образе с BR это делает
`esp_openthread_srp_server_init()`, а здесь его нет.

**Чего это не решает — и это надо понимать.** База SRP-сервера живёт **в
RAM**: сохраняется только порт (`Settings::SrpServerInfo` в
`core/net/srp_server.cpp`), а хосты и сервисы — нет. То есть:

* устройство зарегистрировало свой `_matter._tcp` у SRP-сервера **серверного**
  образа ⇒ запись **потеряна** при смене образа;
* устройство должно **зарегистрироваться заново** — а sleepy-датчик делает
  это не сразу (он просыпается, обновляет регистрацию, и до этого момента
  ответа на mDNS-запрос не будет).

Значит попытка комиссионинга должна **ждать регистрации устройства**, а не
сразу садиться за CASE.


**Проверить на стенде:** `pair 4660 39441506 569` в образе комиссионера, потом
`thread` в его консоли — `children=1`; дальше в логе CHIP'а должно быть
`FindOperationalForStayActive` → `Success`, а не `Device connection failed`.
Со стороны LAN: `dig @224.0.0.251 <node-id>._matter._tcp.local` (или
`avahi-browse -rt`) должен показать запись устройства.

### Разрешение: CASE-сессия поднимается, устройство попало в хаб (12.12.2026)

После предыдущего этапа (`pair 4660 39441506 569` на комиссионере → Thread-сеть
с `children=1`) последний шаг (`FindOperationalForStayActive`) всё ещё падал на
железе: CHIP слал mDNS-запрос `<node-id>._matter._tcp.local`, SRP-сервер в
сопроцессоре имел запись в **своём** домене (`.default.service.arpa.`), а не
`.local`, и CASE-сессия не поднималась. Доведено до конца тремя патчами в
`scripts/matter-patches.py` — проверено на IKEA TIMMERFLOTTE (QR
`MT:M7GA1CEK01FILB5PV00`, vendor 0x117c, product 0x8005):

**1. CHIP спрашивает в домене Thread, а не в `.local`.** В
`Resolver_ImplMinimalMdns.cpp::BuildQuery()` `instanceQName[]` оканчивался
одним label'ом `kLocalDomain = "local"` из `ServiceNaming.h`. По RFC 1035
§2.3.1 каждый DNS-label — отдельный элемент массива (длиной ≤63 байта), а
`WriteQName()` считает длину каждого элемента `strlen()` — поэтому передавать
`"default.service.arpa."` одной строкой **нельзя**: на проводе это станет
один label длиной 21 и парсер отвергнет. Патч вводит **три** label'а
`kThreadDnsSdDomain{1,2,3} = "default", "service", "arpa"` и подставляет их
на место `kLocalDomain`.

**2. Парсер CHIP принимает ответы из того же домена.** `IncrementalResolve.cpp`
держит три суффикса — `kOperationalSuffix`/`kCommissionableSuffix`/
`kCommissionerSuffix` — все оканчиваются `kLocalDomain`. Ответы OT SRP-сервера
приходят с суффиксом `.default.service.arpa.` ⇒ парсер их отбрасывал как
«сервис не наш». Патч заменяет `kLocalDomain` на те же три label'а.

**Плюс к этому `IncrementalResolve.h::kMaxStoredNameLength = 64` мал** —
сериализованное имя `<64-бит-instance>._matter._tcp.default.service.arpa.` =
~69 байт, первый же `mRecordName.Set()` возвращал `CHIP_ERROR_NO_MEMORY`
(`0x0b` в логе `Could not start SRV record processing: b`). Патч увеличивает
лимит до **96** — вмещает домен Thread с запасом.

**3. OT DnssdServer отвечает по multicast, а не по unicast.** В
`core/net/dnssd_server.cpp::Server::Response::Send()` OT отвечает по
`aMessageInfo.GetPeerAddr()` — это link-local адрес CHIP на **lwIP-овом**
«ot»-netif. OpenThread-стек про этот адрес **не знает** (он принадлежит
lwIP-слою), поэтому unicast-пакет на него уходит в радио Thread, ищет внешнего
владельца и исчезает из локальных сокетов. Патч переписывает peer-адрес на
`ff02::fb:5353`; флаг `OT_GLUE_LOOP` (`otMessageSetMulticastLoopEnabled(true)`
в `esp_openthread_netif_glue.c`) доставляет multicast обратно в lwIP «ot»-netif
— CHIP слышит ответ.

**Проверено на стенде (12.12.2026):** `matter.commission --kind 2 --payload
e08b2800442047c4a8b304` → `state: scanning → commissioning → done (entity 768)`
за ~10 с; в консоли мозга `home` показывает
`0x0300 (Tinfoil) sensor chip3: battery=8 temperature=191 humidity=712`, а в
логе thread-c6 — `CASE_Sigma1` → `CASE_Sigma2` → `CASE_Sigma3` →
`Commissioning complete for node ID 0x00414B5300000001: success`. Все три
патча в `scripts/matter-patches.py` под `COMMISSIONER_MODE or APP ==
COMMISSIONER` — применяются только при сборке образа комиссионера. **База
SRP-сервера живёт в RAM**, то есть после смены образа на серверный устройство
придётся ждать, пока оно само перерегистрируется (sleepy-датчики делают это
не сразу) — это известный предел, которое это решение не трогает.

**NXDOMAIN-ответы на первых запросах — норма.** CHIP-парсер отвергает любой
mDNS-ответ с rcode≠0 (`IsValidMdns()` требует zero-opcode и zero-rcode, RFC
6762 §6). OT отдаёт `rcode:3` до того, как устройство зарегистрировало запись
в SRP-сервере; CHIP пишет `DNSSD packet parsing failed (for SRV records)` и
просто повторяет запрос через 1–4 с. Как только устройство регистрируется
(`SrpServer-----: Add new service`), следующий ответ приходит с `rcode:0`,
проходит парсер, CHIP извлекает SRV-запись и начинает CASE.

### Матерный датчик был offline после возврата в серверный образ (12.12.2026)

После успешного комиссионинга TIMMERFLOTTE (см. запись выше) датчик в
приложении был **offline**, значения `null`. Причина: комиссионер владеет
псевдо-чипом 0x03 (все закомиссированные Matter-устройства висят под ним),
публикует HELLO/DECLARE/Heartbeat и подписки на кластеры — но только **пока
он работает**. Сразу после `go_home()` (возврата в серверный образ) чип 0x03
замолкает; `chip_monitor` брейна через 20 с помечает его `SILENT`, приложение
показывает устройство offline, а подписки CHIP всё равно уже порваны —
`DeviceCommissioner` вместе с образом ушёл в другой OTA-слот.

**Step 1 закрыт (12.12.2026; железо проверено):** серверный образ теперь сам
держит псевдо-чип 0x03 живым.
`firmware/thread-c6/main/matter_subscriber.{hpp,cpp}` читает ту же NVS
(`matter/nodes` + `matter/ents`), что писал комиссионер (структуры
`SavedNodes`/`SavedEntity`/`SavedAttr` держатся bit-identical — любой дрейф
приводит к magic mismatch и пустому списку, то есть к тому же «сенсор
пропал»), объявляет chip 0x03 **один раз** (HELLO с тем же `kBootId = 1`,
что и у комиссионера — иначе `radio_coordinator` стирает только что
объявленные сущности как «чип перезагрузился»), пушит DECLARE + DeclareEnd +
Heartbeat, а задача `matter_sub` шлёт heartbeat каждые 5 с. На QUERY от
брейна (например, при пробе silent-чипа) `on_query()` переигрывает тот же
цикл, но **без** HELLO (иначе каждый отвеченный QUERY стал бы новым — и
получилась бы бесконечная петля HELLO↔QUERY, которая выжрала бы UART и
нагрузила `matter_bridge` на пересоздание bridged-endpoint'ов). Собрано в
Docker (`scripts/matter-build.sh thread-c6`): +2.7 КБ к серверному образу,
итог 0x1c2590, свободно 119 KБ в слоте 1.875 МБ. На плате: `matter_subscriber:
loaded Matter node 0x00414b5300000001: 1 entity(ies)` → `the Matter
pseudo-chip (chip 0x03) announced itself` (ровно один раз) → `chip 0x03
announced 1 entity(ies)` (ответ на один-два QUERY брейна подряд, потом
тишина). В приложении: датчик **online**, `3:0300`/`3:0300:h` — bridged
endpoints на месте, UniqueID восстановлены.

**Шаг 2 — живые значения (реализован, см. ниже).** Что НЕ работало: STATE-значения
атрибутов (температура, влажность, батарея). Брейн держит их **только в
памяти** — после его же перезагрузки или выключения чипа (HELLO со сброшенным
boot_id) они стираются. Причина была в том, что **подписка жила только в
образе комиссионера**: он подписывался на устройство во время
комиссионирования, а потом уходил обратно в серверный образ (`go_home()`) —
и подписка исчезала вместе с ним. Устройство оставалось в приложении (таблица
узлов в NVS, `matter_subscriber.cpp` её переобъявляет), но показания
замирали на том, что было в момент комиссионирования: в приложении — «0» вместо
температуры и влажности.

Шаг 2 решён так: серверный образ **сам подписывается** на сохранённые узлы и
публикует отчёты как STATE. Четыре препятствия были сняты так:

- **mDNS-резолвер в домене Thread.** Серверный образ сейчас на
  `CONFIG_USE_MINIMAL_MDNS=n` (платформенный mDNS через `espressif/mdns`),
  который ищет `_matter._tcp.local` на Wi-Fi netif. Thread-устройство
  зарегистрировано в `.default.service.arpa.` через SRP на «ot»-netif — его
  там не найти. Три патча из `scripts/matter-patches.py` (три label'а домена,
  расширение `kMaxStoredNameLength` до 96, multicast-ответ OT DnssdServer)
  применяются сейчас **только** к образу комиссионера
  (`COMMISSIONER_MODE or APP == COMMISSIONER`). Для серверного образа надо
  либо распространить патчи туда же (но тогда потеряется публикация
  `_matter._tcp` в LAN для Apple Home), либо хранить operational-адрес
  устройства рядом с `node_id` в NVS и подкладывать его прямо в
  `OperationalSessionSetup`, минуя DNS-SD.
  → **Сделано второе**: комиссионер пишет operational-адрес в NVS
  (`core/matter_addr.hpp`), серверный образ отдаёт его CHIP'у как
  **fallback**-адрес (патч 13). DNS-SD по-прежнему пробуется первым — если
  устройство доступно по LAN, находится именно оно.
- **Сосуществование CHIP server + controller.** `esp_matter::start()` уже
  поднимает `chip::Server` (аксессуар для Apple Home) с фабрикой 1. Добавить
  `matter_controller_client::init(kNodeId, kFabricId=1, kUdpPort)` поверх —
  он возьмёт ту же фабрику (устройство в ней уже есть, commissioner при
  комиссионинге добавил его). Риск: вторая UDP-слушалка на 5580, конфликт за
  session manager — не проверено.
  → **Не понадобилось**: `subscribe_command::send_command()` под
  `CONFIG_ESP_MATTER_ENABLE_MATTER_SERVER` использует **серверный**
  CASE-менеджер, отдельный клиент контроллера не нужен.
- **Бюджет флеша.** Сейчас запас 119 КБ. `esp_matter_controller` при
  реальном использовании потянет subscribe-command, read-command, CASESession
  resolve — +несколько десятков КБ. Если упрёмся, придётся выключать ещё
  Matter-кластеры через patch 7.
  → **Проверено сборкой** (см. «собранный размер образа» ниже).
- **Слой owner-хука.** Report приходит на callback CHIP; его надо обрабатывать
  в своей worker-задаче (как в `commissioner.cpp::handle_attribute`), иначе
  `publish` пойдёт из под `ScopedChipStackLock` и повесит стек на таскинг-лок.
  → **Сделано**: `matter_subscription.cpp` декодирует отчёт в callback'е и
  публикует из своей задачи через очередь.

До Step 2 быстрый обходной путь, который работает сейчас: перепрокомиссионер
устройство после перезагрузки хаба/перепрошивки чипа — комиссионер прогонит
`handle_descriptor`, опубликует свежие STATE для всех атрибутов, они
попадут в реестр брейна и в приложение.

**Step 2 — подшаг A: операционный адрес в NVS (собрано хост-тестами; железо
— нет).** Серверный образ без mDNS-патчей Thread'овский домен не резолвит
(они только у комиссионера, см. выше), поэтому пойдём другим путём: пусть
комиссионер при первой же удачной CASE-сессии **сохраняет operational-адрес
устройства в NVS**, а серверный образ читает его и подкладывает в CHIP
напрямую, минуя DNS-SD. Подшаг A — только персист; сам controller в серверном
образе и подписка по сохранённому адресу — это B/C/D.

- **`core/matter_addr.hpp`** (портабельный, host-tested) описывает блоб NVS
  `matter/addrs`: магик `MTAD` + 4 слота по 19 байт (`used` u8 + `port` u16
  LE + 16 байт IPv6). Схема явно сериализуется (не `memcpy` struct'а), чтобы
  layout не разъехался между двумя образами. 8 новых тестов
  (`core/test/test_matter_addr.cpp`): пустая таблица, один адрес, все четыре
  слота, битые длина/магик/`used`, слишком маленький буфер, стабильность
  байтов; 538/538 host.
- **Комиссионер (`firmware/thread-c6/main/commissioner.cpp`)**: кэш
  `g_addrs` + `load_addrs()`/`save_addrs()`; в `handle_attribute()` после
  первого успешного отчёта узла за загрузку (на следующий отчёт флаг
  `RuntimeNode::addr_saved` закрывает путь) комиссионер зовёт
  `DeviceCommissioner::CASESessionMgr()->GetPeerAddress(scoped_node_id,
  peer)` под `ScopedChipStackLock`, вытаскивает 16 байт IPv6 через
  `PeerAddress::GetIPAddress().WriteAddress()` + порт, сравнивает с
  сохранённым и пишет в NVS только при изменении (иначе износ ячейки). Это
  самый ранний момент: `CASESessionMgr` кэширует адрес с момента
  установления CASE, а отчёт идёт уже после неё. `handle_unpair()` обнуляет
  слот и сохраняет — иначе следующее устройство в тот же слот подхватит
  зомби-адрес. `kSlots == core::matter::kAddrSlots` закреплено
  `static_assert`'ом, чтобы блоб не разошёлся при будущих правках.
- **Серверный образ (`firmware/thread-c6/main/matter_subscriber.cpp`)**:
  `load_from_nvs()` читает `matter/addrs` и кладёт в `Slot::addr`; старая
  NVS без этого блоба — норма (`SavedAddr::used = false`, лог «no address
  yet»). Логирует адрес (укороченно, для бут-лога) по каждому узлу. Код
  открытия сессии по сохранённому адресу — это подшаг C.

**Не сделано в этой итерации (идут следом):** поднять
`matter_controller_client::init()` в серверном образе (B), построить
подписку из сохранённого адреса минуя DNS-SD (C), owner-hook публикации
STATE из потока CHIP в шину (D), устойчивость к смене адреса (E — вероятно
через mDNS на LAN или хук в `UpdatePeerAddress`). Пока B/C не сделаны,
значения атрибутов после возврата из комиссионера остаются `null`, как и
раньше — но данные для подписки теперь в NVS и переживают ребут мозга.

**Step 2 — подшаг B/C, фундамент (CHIP-патчи; собрано, железо — нет):**
Два новых патча в `scripts/matter-patches.py` готовят почву для подписки в
серверном образе, **не меняя его поведения сегодня** — код подписки в
`matter_subscriber.cpp` появится следующей итерацией, когда это можно
проверить на железе.

- **Подшаг B отпадает** (проверено в CHIP SDK): `subscribe_command::send_command()`
  (esp-matter `components/esp_matter_controller/commands/.../subscribe_command.cpp`)
  под `CONFIG_ESP_MATTER_ENABLE_MATTER_SERVER` вызывает
  **`chip::Server::GetCASESessionManager()->FindOrEstablishSession(...)`** —
  то есть использует **серверный** CASE-менеджер (тот, который уже поднят
  для Apple Home-аксессуара). Отдельный `matter_controller_client::init()`
  не нужен: ~40 КБ флеша сэкономлено, конфликт двух SessionManager'ов на
  одной фабрике не возникает. Серверный образ уже линкует
  `esp_matter_controller` ровно для этого пути.
- **Патч 13 — `CHIP_CONFIG_ENABLE_ADDRESS_RESOLVE_FALLBACK=1`.**
  `OperationalSessionSetup::SetFallbackResolveResult(const ResolveResult&)`
  (`src/app/OperationalSessionSetup.h`) ждёт эту define'у, иначе весь метод
  исключён препроцессором. Включается в `src/include/platform/CHIPDeviceConfig.h`
  (upstream — 0). Поведение: CHIP сначала пробует DNS-SD; если за
  `CHIP_CONFIG_ADDRESS_RESOLVE_FALLBACK_TIMEOUT_SECONDS` (5 с по умолчанию)
  ответа нет — берёт сохранённый fallback и идёт в CASE. Патч только у
  серверного образа (BRIDGE без `--commissioner`): в комиссионере путь
  установки адреса другой, через esp_matter_controller.
- **Патч 14 — публичный аксессор `FindSessionSetupForNode`.**
  `CASESessionManager::FindExistingSessionSetup` — приватный, но нам нужно
  добраться до объекта `OperationalSessionSetup` конкретного peer'а *до*
  того, как `FindOrEstablishSession` запустит DNS-SD lookup. Патч добавляет
  в заголовок public inline-обёртку:
  ```cpp
  OperationalSessionSetup* FindSessionSetupForNode(const ScopedNodeId& peerId)
  { return FindExistingSessionSetup(peerId, /*forAddressUpdate=*/false); }
  ```
  Имя уникально, грепом ищется. Патч тоже только у серверного образа.

**Step 2 — подшаги B/C/D (собрано; железо проверено 13.12.2026).** Серверный образ теперь
**подписывается** на сохранённые узлы и публикует отчёты как STATE. Это и
было причиной «датчик в хабе, а температура — 0»: подписка жила только в
образе комиссионера, а он уходит обратно в серверный образ сразу после
комиссионирования.

- **Новый модуль `firmware/thread-c6/main/matter_subscription.{hpp,cpp}`**
  (только серверный образ). Он:
  1. берёт узлы из NVS (`matter/nodes`, `matter/ents`, `matter/addrs`) — тот
     же источник, что и `matter_subscriber.cpp`, поэтому таблица одна и
     рассинхрона быть не может;
  2. для каждого узла строит пути подписки из `SavedAttr` (endpoint, cluster,
     path) и открывает CASE-сессию;
  3. отчёты, приходящие в callback CHIP, декодируются **там же** (TLV-reader
     умирает вместе с callback'ом) и кладутся в очередь; отдельная задача
     публикует их как STATE через Bus — публиковать из callback'а нельзя,
     Bus берёт мьютекс, а CHIP — стековый лок (взаимная блокировка);
  4. отчёт сопоставляется с атрибутом по (endpoint, cluster, path) — это и
     есть единственный способ понять, чьё это показание: сущность хаба
     склеивает несколько эндпоинтов Matter (температура + влажность — одна
     карточка в приложении).
- **Сопоставление отчёта вынесено в `core/matter_entity.hpp`**
  (`match_report`), чтобы его можно было проверить host-тестами: 2 новых
  теста в `core/test/test_matter_entity.cpp` (540/540 host).
- **Fabric index берётся из таблицы фабриков самого сервера**
  (`chip::Server::GetInstance().GetFabricTable()`), а **не** из
  `esp_matter::controller::get_fabric_index()`: последний отвечает за
  *контроллер*, а `set_fabric_index()` в этом образе никто не зовёт — он
  остался бы «undefined», и сессия искалась бы в несуществующей фабрике.
- **Fallback-адрес заряжается штатным способом CHIP.** Оказалось, что
  патч 14 (`FindSessionSetupForNode`) **не нужен**: у
  `CASESessionManager::FindOrEstablishSession` есть параметр
  `fallbackResolveResult`, и он заряжает fallback в сессию **до** запуска
  DNS-SD lookup'а (`CASESessionManager.cpp`). Патч 14 удалён из
  `scripts/matter-patches.py`. Остался только патч 13
  (`CHIP_CONFIG_ENABLE_ADDRESS_RESOLVE_FALLBACK=1`) — без него сам метод
  `SetFallbackResolveResult` вырезан препроцессором.
- **Порядок вызовов:** сначала `FindOrEstablishSession` с fallback'ом (сессия
  создаётся и в неё кладётся адрес), потом `subscribe_command` — он
  открывает сессию *без* fallback'а, но CHIP переиспользует уже существующую
  сессию, а она — та, с fallback'ом.
- **Одно отступление от плана:** CHIP-контроллер пришлось **включить** в
  серверном образе (`CONFIG_ESP_MATTER_CONTROLLER_ENABLE=y` в
  `sdkconfig.defaults.matter`). Команда подписки
  (`esp_matter_controller_subscribe_command.cpp`) компилируется только при
  этой define'е, а без неё линковщик даёт
  `undefined reference to subscribe_command::send_command()`. Сам
  *комиссионер* при этом остаётся выключенным (`ESP_MATTER_COMMISSIONER_ENABLE`
  зависит от выключенного сервера), и esp-matter при включённом сервере
  исключает из сборки клиента контроллера — то есть подтягивается только
  командный слой, а не машинерия комиссионирования.
- **Подшаг E (смена адреса)** — не сделано: `OperationalSessionSetup` при
  неуспехе CASE переходит в `NeedsAddress`, и подписка не переподнимется
  сама. Устройство сменило адрес — надо перекомиссионировать (или добавить
  периодический «nudge»). Это следующая итерация.

**Три дефекта, которые нашлись только на железе (и не нашлись бы на
хост-тестах):**

1. **`INVALID_FABRIC_INDEX` — `subscribe_command` спрашивает сессию у
   `get_fabric_index()`, а его никто не задаёт.** В серверном образе
   `esp_matter::controller::set_fabric_index()` не вызывается, и индекс
   остаётся 0 (`kUndefinedFabricIndex`) ⇒ сессия ищется в несуществующей
   фабрике. Фикс: индекс берётся из таблицы фабриков самого сервера
   (`chip::Server::GetInstance().GetFabricTable()`) и **передаётся в
   `set_fabric_index()`** — иначе команда SDK его не увидит.
2. **Первая попытка подписки всегда проходит мимо: датчик спит.** В логе
   запрос DNS-SD уходил на 2775 мс, а сервис устройства появлялся в SRP-базе
   только на 10 405 мс. DNS-SD-окно истекло раньше, чем sleepy-устройство
   проснулось. Фикс: **задача `matter_retry`** повторяет попытку каждые 30 с,
   пока подписка не поднялась (`subscribe_command` сообщает об установлении
   через `subscription_established_cb`).
3. **Адрес не сохранялся: он ждал первого отчёта, а отчёт может не
   прийти.** Комиссионер писал operational-адрес только из
   `handle_attribute` — то есть по первому отчёту устройства. У sleepy-датчика
   отчёта может не быть минутами, а комиссионер уходит домой раньше. Фикс:
   адрес пишется **при чтении Descriptor'а** (`handle_descriptor`) — это
   гарантированно после успешной CASE-сессии.

**Ещё один дефект, найденный на железе 14.12.2026: образ комиссионера
паниковал при генерации NOC.** Симптом был громкий: чип, загрузившийся со
второго OTA-слота (образ комиссионера), падал при каждом старте и уходил в
цикл:

```
chip[CTL]: Generating NOC
Guru Meditation Error: Core  0 panic'ed (Stack protection fault).
Detected in task "main" at 0x40035b92
Stack pointer: 0x40848680
Stack bounds: 0x40848694 - 0x4084a090
```

Второе падение следом — `Load access fault` на записи coredump. Последствия:
комиссионирование не работало вообще («the co-processor said nothing for 180
s» — мозг сдавался через три минуты), а **статусный LED чипа оставался синим**
(состояние `Booting` — до `Ready` чип не доходил).

Причина: генерация NOC — это подпись attestation'а с P-256, а у ESP32-C6
ускоритель P-256 сломан, поэтому подпись считается программно, **на стеке
вызывающей задачи**. Вызывающая задача — `main`, а у неё
`CONFIG_ESP_MAIN_TASK_STACK_SIZE=6144` (из `sdkconfig.defaults`, где этот
размер нужен для UART-моста и старта OpenThread). Стека не хватало на 20
байт ниже его же защиты.

**Почему это не заметили раньше.** В `sdkconfig.defaults.commissioner` уже
есть `CONFIG_CHIP_TASK_STACK_SIZE=15360` с комментарием «P-256 хочет
щедрый стек» — но это стек **задачи CHIP**, а NOC генерируется в `main`.
Поэтому 6144 и осталось.

Фикс (`64fc69a`): `CONFIG_ESP_MAIN_TASK_STACK_SIZE=12288` в
`sdkconfig.defaults.commissioner` — стек задачи `main` стал таким же, как
стек задачи CHIP. Образ не пострадал: это стек, а не буфер, и свободной
памяти после CHIP-стека у комиссионера ~180 КБ.

Проверено на железе: пересобрано и прошито во второй OTA-слот →

```
chip[CTL]: Generating NOC
matter_bridge: commissioner ready
cmsr-mode: the Matter commissioner is up (node 112233, fabric 1)
cmsr-mode: the mDNS resolver is up (the commissioner's queries go out over Thread)
```

Чип стоит, BLE-скан видит рекламу вокруг, и попытка комиссионирования
получает от чипа **ответ** (а не трёхминутный таймаут).

**Побочное знание (про otadata).** Пока комиссионер падал, он не доходил до
`go_home()`, и чип оставался в нём: `switch_to_other()` ставит otadata на
слот 1, а вернуть её на слот 0 мог только сам комиссионер. Лечится стиранием
раздела otadata (0x1d000) — **целиком, 8 КБ**: запись о выбранном слоте
лежит во второй половине раздела, и стирание только первых 4 КБ ничего не
меняет.

**Ещё одно: wipe стирал таблицу Matter-узлов.** `main.cpp` делает
`nvs_flash_erase()`, когда `boot_id > 50`, — а `boot_id` считал **все
загрузки**, а не только краши. Открытие USB-порта сбрасывает чип (`rst:0x15`),
так что на стенде (где консоль открывают по десять раз) счётчик доходил до 50
и **таблица Matter-узлов (`matter/nodes`) стиралась** — датчик выпадал из
хаба. Два фикса:
- `nvs_boot_id::next_boot_id(bool crashed)` — счётчик растёт **только** после
  паники/watchdog'а/CPU lockup'а, а обычный старт его сбрасывает в 1;
- wipe больше не стирает таблицу Matter: блобы `matter/nodes`, `matter/ents`,
  `matter/addrs` читаются перед стиранием и пишутся обратно — ровно как
  датасет Thread-сети.

**Четвёртый дефект, и самый неочевидный: чипу нужны часы.** После wipe
подписка не поднималась, хотя устройство было в сети и отвечало. Лог показывал
`Received Sigma2 msg` → `StatusReport` → `CHIP:0x00000071`
(`INVALID_FABRIC_INDEX`). Разбор `CASESession::SetEffectiveTime()`
(`CASESession.cpp`): без стенного времени CHIP использует «last known good
time», а sleepy-датчик **не умеет** проверять срок наших operational
credentials без часов — и отвечает отказом. Пока сессия возобновлялась из
кэша (`CASE_Sigma2Resume`), время не спрашивалось, и всё работало; после
перезагрузки кэша нет, и CASE падал.

Фикс: **SNTP в thread-c6** (`esp_netif_sntp`, `pool.ntp.org`, по Wi-Fi) —
как в мозге. Без стенного времени Matter-аксессуар тоже работает вслепую:
Apple Home не видит его, а подписки не поднимаются.

**Железо (13.12.2026):** TIMMERFLOTTE перекомиссионирован (QR
`MT:M7GA1CEK01FILB5PV00`), в приложении:
`temperature: 202` (20.2 °C), `humidity: 602` (60.2 %), `battery: 8` (8 %).
В логе серверного образа:
`matter_subscriber: loaded Matter node 0x00414b5300000001: 1 entity(ies), addr
[fda6:0447:…:3765]:5540` → `the Matter fabric index is 1` → `subscription
0x9e83f5f0 to node 0x00414B5300000001 is established` (через 1281 мс).
Отчёты приходят по всем трём атрибутам (температура `0x0402/0x0000`, влажность
`0x0405/0x0000`, батарея `0x002F/0x000C`). **Значения переживают перезагрузку
чипа** — после ресета подписка поднимается заново за ~1.2 с.

**Железо (14.12.2026): полный цикл и unpair.** Тот же датчик перекомиссионирован
заново и прошёл путь целиком — от BLE-скана до значений в Apple Home:

```
matter_subscriber: loaded Matter node 0x00414b5300000001: 1 entity(ies), addr [fda6:0447:…:e44e]:5540
chip[DIS]: OperationalSessionSetup[<00414B5300000001, 1>]: Address resolution timed out, using fallback address
chip[EM]: <<< Msg TX ... CASE_Sigma1 ... [fda6:447:3582:7fd3:663a:7fb6:b9f1:e44e]:5540
chip[EM]: >>> Msg RX ... CASE_Sigma2Resume
matter_subscr: subscription 0x669e7f28 to node 0x00414b5300000001 is established
matter_bridge: STATE -> Matter ep=5 Temperature=2300
matter_bridge: STATE -> Matter ep=6 Humidity=5410
```

**Про «проблему B» (SRP→LAN отражение) — она обходится, и вот чем.** Строка
`Address resolution timed out, using fallback address` — это ровно тот сценарий,
о котором [docs/task-matter-case-session.md](task-matter-case-session.md) писал
«без отражения SRP→LAN комиссионер не найдёт устройство». Но адрес устройства
**не обязан приходить из SRP**: комиссионер сохраняет его в NVS при чтении
Descriptor'а (`persist_operational_address`), а серверный образ читает и
подставляет его как fallback. Проверено: LAN-mDNS на
`00414B5300000001._matter._tcp.local` **по-прежнему не отвечает** (проблема B в
силе), но CASE идёт напрямую по Thread-адресу и подписка поднимается. Значит
**проблема B — не блокер для чтения данных устройства**, а только для поиска
устройства с нуля (когда адреса ещё нет в NVS).

**Unpair Matter-устройства — проверено на железе (14.12.2026).** `unpair 0x0300`
через протокол приложения:

```
brain-s3: app: req unpair -> ok
brain-s3: unpair 0x0300 done: told the Matter chip to drop its bridged endpoint
matter_subscriber: unpair: removed Matter node 0x00414b5300000001 (1 entity(ies))
matter_bridge: undeclare entity 0x0300: removed Matter endpoint 5 (ok)
matter_bridge: undeclare entity 0x0300: removed Matter endpoint 6 (ok)
```

Сняты **оба** эндпоинта комбинированного сенсора (температура + влажность — они
живут на разных эндпоинтах Matter). После перезагрузки чипа таблица чистая:
`bridge table: 1 of 20 slots used`, `no Matter devices persisted — chip 0x03 stays
absent` — **призрака в Apple Home не остаётся**.

**Найденный дефект (задача #29) — исправлен 14.12.2026.** После unpair
*последнего* Matter-устройства чип 0x03 не засыпал:
`matter_subscriber::unpair()` чистил слот и сохранял NVS, но **не останавливал
`heartbeat_task`** — псевдочип продолжал слать Heartbeat, у него не было ни
одного DECLARE, и мозг считал его пропавшим: `chip 0x03 (matter) LOST: silent
for 20 s` / `is back after 30 s` по кругу (шум в журнале событий). При загрузке
с пустой таблицей чип 0x03 не поднимается вовсе (`chip 0x03 stays absent`) —
то есть после ребута чисто, а до ребута шумит.

Фикс: флаг `g_quiet` в `matter_subscriber.cpp` зеркалит пустоту таблицы;
`heartbeat_task()` и `on_query()` его уважают, `unpair()` ставит его, когда
таблица опустела, `start()` снимает при непустой таблице. Правило простое:
**чип существует ровно тогда, когда в таблице есть устройство.**

Проверено на железе: `the last Matter device is gone — chip 0x03 goes quiet` →
`chip 0x03 (matter): SILENT, last rx 188s ago` (счётчик растёт — ответов нет
вообще) → в журнале событий flap пропал (ни одного `resumed` после unpair,
где раньше был каждый минуту).

На комиссионирование правка не влияет: `matter_subscriber.cpp` линкуется только
в серверный образ (`CMakeLists.txt`, ветка без `KS_COMMISSIONER`).



## Thread RCP mode (idea)

Running the full Matter + Thread + BLE stack on the C6 leaves ~181 KB heap with
9 bridged endpoints and a fabric — tight enough to cause watchdog reboots during
init. The alternative: **switch the C6 to Radio Co-Processor (RCP) mode** and
run the Matter/Thread host stack on the brain S3, which has 320 KB SRAM + 2 MB
PSRAM (present, not yet enabled). The C6 becomes a thin 802.15.4 radio driven
over UART/SPI by the host; Espressif's `esp-thread-br` supports this pattern.

Pros: memory is no longer the bottleneck, the number of bridged endpoints is
limited only by the S3's resources, and the C6 firmware becomes trivial (just
the RCP image). Cons: major architectural change — the UART link between brain
and C6 would carry the Thread/spinel protocol instead of hubproto, and the
Matter data model would live on the brain rather than on a separate chip. The
brain's Wi-Fi could serve as the Thread backbone directly (Border Router on the
S3). Evaluate if the current approach hits a wall beyond ~12 endpoints.

## Traps to watch

- Matter certs + BLE + Thread + WiFi + our UART link — the runtime is busy.
  Watchdog-friendly, but not much headroom on one C6.
- Test roots are OK for personal use but Apple Home will occasionally flag
  the accessory as "uncertified" — not a bug, just the UX.
- Thread's own commissioning (`ot ba start` etc.) is separate from Matter's —
  they cooperate but the invariants are subtle.
- Matter's spec is _large_; we implement only the clusters we bridge, not
  everything. Keep the SPEC §6.1 mapping table as the single source of truth
  for what maps to what.
