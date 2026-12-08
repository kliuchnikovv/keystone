#!/usr/bin/env python3
"""Patch the esp-matter sources inside the build container.

The container image ships esp-matter release/v1.6 unmodified. A few spots in
it have to be adjusted for the brain (ESP32-S3-Zero) build; every patch below
touches only the in-container copy — the image itself is `--rm`'d after the
build, so nothing leaks back to the host.

Run inside the container (scripts/matter-build.sh does that for us):

    python3 /project/scripts/matter-patches.py [--app brain-s3|thread-c6] [esp-matter-root]

`--app` selects the patch set: the controller-only patches (the brain runs a
Matter controller, the thread-c6 only a bridge) are skipped for the bridge, and
the patches that every app needs are applied to both.

The script is idempotent: a patch that is already applied is skipped, and a
source that does not contain the expected text is a hard error (so a future
upstream release cannot silently skip a patch we still need).
"""
import sys
from pathlib import Path

APP = "brain-s3"
COMMISSIONER_MODE = False
ROOT = Path("/opt/espressif/esp-matter")

_argv = sys.argv[1:]
if _argv and _argv[0] in ("--app", "-a"):
    APP = _argv[1]
    _argv = _argv[2:]
if _argv and _argv[0] == "--commissioner":
    # The co-processor's commissioner image: the CHIP controller, but it has to
    # fit the OTA slot, so the cluster pruning applies to it as well.
    COMMISSIONER_MODE = True
    _argv = _argv[1:]
if _argv:
    ROOT = Path(_argv[0])

BRAIN = "brain-s3"
BRIDGE = "thread-c6"
# commissioner-c6: a throwaway harness that runs the CHIP controller on a bare
# C6 (docs/commissioner-swap.md, docs/matter-backlog.md §10 fork F2). It wants
# the same controller patches as the brain, and nothing bridge-specific.
COMMISSIONER = "commissioner-c6"
# Controller apps: everything that links esp_matter_controller — the pairing
# command fix, the nimble backend fixes, the DataModelLogger cutouts, the
# cluster pruning. The PSRAM move of the controller singleton is also here;
# on the C6 EXT_RAM_BSS_ATTR is a no-op (no CONFIG_SPIRAM_ALLOW_BSS_SEG_...),
# so the patch is still applied but it has no effect — the singleton lands
# in internal BSS, which is exactly what the Stage 0 measurement wants.
CTRL_APPS = (BRAIN, COMMISSIONER)
ALL = (BRAIN, BRIDGE, COMMISSIONER)

# The apps that link the CHIP controller *in this build*. The co-processor's
# commissioner image is the thread-c6 app built with --commissioner: it runs the
# very same controller as the brain, so it wants the very same controller
# patches (the PSRAM move is a no-op on the C6, but the nimble backend fixes
# are not — they are what keeps the BLE connection alive long enough for
# PASE to happen).
if COMMISSIONER_MODE and APP == BRIDGE:
    CTRL_APPS = CTRL_APPS + (BRIDGE,)

# --- 1) missing using-declaration in the pairing command -------------------
#
# esp_matter_controller_pairing_command.cpp in release/v1.6 uses the bare name
# `PeerAddress` but forgets `using chip::Transport::PeerAddress;` at file
# scope. The sibling file esp_matter_controller_console.cpp has exactly that
# using-declaration, so this is clearly an upstream omission.
PAIRING_CMD = ROOT / "components/esp_matter_controller/commands/esp_matter_controller_pairing_command.cpp"
PEER_OLD = "using namespace chip::Controller;\n"
PEER_NEW = "using namespace chip::Controller;\nusing chip::Transport::PeerAddress;\n"

# --- 2) the controller singleton does not fit into internal DRAM ------------
#
# esp_matter_controller_client.h keeps the controller singleton
# (`matter_controller_client::get_instance()`) as a function-local static. The
# class embeds a full CHIPDeviceController, so the singleton is 130 KB of .bss
# in internal DRAM — on the S3-Zero that is more than half of the heap the BLE
# controller needs in one contiguous block, and it is why the brain ran out of
# internal RAM inside CHIP's own init (esp-aes: Failed to allocate memory ->
# DRBG abort). EXT_RAM_BSS_ATTR moves it to PSRAM (.ext_ram.bss), where the
# CHIP stack happily reads and writes it. ESP-IDF's own ESP32-S3 RAM-optimised
# Matter config does the same thing for the Matter library's BSS.
#
# NOTE: only plain data may carry that attribute — an object with a
# polymorphic member gets its vptr initialised as a constant in .ext_ram.bss
# (NOBITS) and the first virtual call dies in LoadProhibited.
CLIENT_HDR = ROOT / "components/esp_matter_controller/core/esp_matter_controller_client.h"
PSRAM_OLD = "#include <esp_log.h>\n"
PSRAM_NEW = "#include <esp_attr.h>\n#include <esp_log.h>\n"
SINGLE_OLD = "        static matter_controller_client s_instance;\n"
SINGLE_NEW = "        EXT_RAM_BSS_ATTR static matter_controller_client s_instance;\n"

# --- 3) a failed MTU exchange must not kill the connection -----------------
#
# In the ESP32 NimBLE backend of CHIP, the GAP "connected" event handler
# negotiates the ATT MTU first and gives up on the whole connection if that
# fails:
#
#     rc = ble_gattc_exchange_mtu(gapEvent->connect.conn_handle, NULL, NULL);
#     if (rc != 0) { return CHIP_ERROR_INTERNAL; }
#
# On the S3 the exchange fails, the returned CHIP_ERROR_INTERNAL reaches the
# gap event handler, which then *disables the CHIPoBLE service*: the BLE layer
# is deinitialised and the freshly established connection is torn down before
# the commissioner ever gets to the GATT discovery (and thus to PASE). We log
# the reason and keep the connection — a smaller MTU is survivable, a dead
# connection is not.
NIMBLE_CPP = (ROOT / "connectedhomeip/connectedhomeip/config/esp32/third_party/"
              "connectedhomeip/src/platform/ESP32/nimble/BLEManagerImpl.cpp")
MTU_OLD = """    rc = ble_gattc_exchange_mtu(gapEvent->connect.conn_handle, NULL, NULL);
    if (rc != 0)
    {
        return CHIP_ERROR_INTERNAL;
    }
"""
MTU_NEW = """    rc = ble_gattc_exchange_mtu(gapEvent->connect.conn_handle, NULL, NULL);
    if (rc != 0)
    {
        // keystone: keep the connection alive. Returning an error here used to
        // disable the CHIPoBLE service, which deinitialised the BLE layer and
        // tore the connection down before the commissioner could start PASE.
        ESP_LOGW(TAG, "ble_gattc_exchange_mtu failed: %d (keeping the connection)", rc);
    }
"""

# --- 9) the BLE scan must say what it saw (and that it ended) ----------------
#
# Two things are invisible in the log, and both of them are exactly what a
# commissioning attempt hangs on:
#
#  a) The advertisement the scanner received. Upstream logs it with
#     ESP_LOG_BUFFER_HEX (DEBUG level), so on a build with the default log
#     level the scanner is silent — there is no way to tell "the radio heard
#     nothing" from "the radio heard something the filter threw away". The
#     filter itself is strict (it wants the 0xFFF6 service data with at
#     least 11 bytes of it), so "threw it away" is a real possibility.
#
#  b) The end of the scan window. `BLE_GAP_EVENT_DISC_COMPLETE` clears the
#     scanning flag but does NOT tell the delegate that the scan is over —
#     only StopScan() does that. So when the 60-second window expires with
#     no device in sight, the commissioner never hears about it: no
#     OnConnectionError, no OnPairingComplete, and the attempt stays
#     "running" forever. The next attempt then fails with "busy", and the
#     app sits on "Looking for the device..." until the hub's own timeout.
#
# So: log the advertisement at INFO, and report the end of the window.
#
# The scan's end is reported the way a failed connection is reported, so
# that the pairing delegate's own error path runs (that is the path that
# ends the attempt and tells the hub why).
SCANNER_CPP = (ROOT / "connectedhomeip/connectedhomeip/src/platform/ESP32/nimble/"
               "ChipDeviceScanner.cpp")
SCAN_ADV_OLD = """    case BLE_GAP_EVENT_DISC: {
        /* Try to connect to the advertiser if it looks interesting. */
        ESP_LOG_BUFFER_HEX("BLE Scanner", event->disc.data, event->disc.length_data);
        scanner->ReportDevice(event->disc.data, event->disc.length_data, event->disc.addr);
        return 0;
    }
"""
SCAN_ADV_NEW = """    case BLE_GAP_EVENT_DISC: {
        /* Try to connect to the advertiser if it looks interesting. */
        // keystone: at INFO, not DEBUG — this is the only way to tell
        // "the radio heard nothing" from "the radio heard something the
        // filter dropped", and on the commissioning path those two look
        // exactly the same from the outside.
        ESP_LOGI("BLE Scanner", "advertisement (%u bytes):", (unsigned) event->disc.length_data);
        ESP_LOG_BUFFER_HEX("BLE Scanner", event->disc.data, event->disc.length_data);
        scanner->ReportDevice(event->disc.data, event->disc.length_data, event->disc.addr);
        return 0;
    }
"""
SCAN_DONE_OLD = """    case BLE_GAP_EVENT_DISC_COMPLETE: {
        scanner->mIsScanning = false;
        return 0;
    }
"""
SCAN_DONE_NEW = """    case BLE_GAP_EVENT_DISC_COMPLETE: {
        scanner->mIsScanning = false;
        // keystone: the scan window is over and the delegate was not told.
        // Without this the attempt never ends: the pairing delegate only
        // hears about a failed connection, and the window expiring is not
        // one. Report it the same way a failed connection is reported, so
        // the attempt fails with a reason instead of hanging.
        ESP_LOGI("BLE Scanner", "the scan window is over");
        scanner->mDelegate->OnScanComplete();
        return 0;
    }
"""

# --- 10) the BLE layer must say whether it came up ---------------------------
#
# The commissioner on the C6 scans for the device over BLE, and the scan
# produces nothing at all: not even the "Discriminator did not match" that
# would at least prove the radio heard something. From the outside, "the
# radio heard nothing" and "the radio was never switched on" look exactly
# the same.
#
# So say what happens: whether the NimBLE host came up, and what the scan
# itself returned. Without it, the only way to tell is to read the upstream
# source and guess.
BLE_INIT_OLD = """    ble_store_config_init();
    nimble_port_freertos_init(bleprph_host_task);
"""
BLE_INIT_NEW = """    ble_store_config_init();
    nimble_port_freertos_init(bleprph_host_task);
    // keystone: say that the BLE layer is up — without this a scan that
    // finds nothing is indistinguishable from a radio that never started.
    ESP_LOGI("BLE Manager", "the BLE layer is up (NimBLE host started)");
"""
SCAN_START_OLD = """    rc = ble_gap_disc(ownAddrType, (timeout * 1000), &discParams, OnBleCentralEvent, this);
    if (rc != 0)
"""
SCAN_START_NEW = """    ESP_LOGI("BLE Scanner", "starting the BLE scan for %u s", (unsigned) timeout);
    rc = ble_gap_disc(ownAddrType, (timeout * 1000), &discParams, OnBleCentralEvent, this);
    ESP_LOGI("BLE Scanner", "ble_gap_disc returned %d", rc);
    if (rc != 0)
"""

# --- 4) cancelling a connect must not panic on a dead host -----------------
#
# CancelConnect() calls ble_gap_conn_cancel(), which asks the NimBLE host
# whether it is enabled — ble_hs_is_enabled() reads the host context. If the
# BLE layer has already been deinitialised (which is exactly what happens
# after the service was disabled in 3), that context is gone and the S3 dies
# with a LoadProhibited panic in ble_hs_is_enabled. The connection we would
# cancel is gone in that case anyway, so skip the call.
CANCEL_OLD = """void BLEManagerImpl::CancelConnect(void)
{
    int rc = ble_gap_conn_cancel();
    VerifyOrReturn(rc == 0, ChipLogError(Ble, "Failed to cancel connection rc=%d", rc));
}
"""
CANCEL_NEW = """void BLEManagerImpl::CancelConnect(void)
{
    // keystone: ble_gap_conn_cancel() -> ble_hs_is_enabled() dereferences the
    // NimBLE host context. After the CHIPoBLE service was disabled the BLE
    // layer is gone and that read panics the ESP32-S3 with LoadProhibited.
    ChipLogError(Ble, "CancelConnect: skipping ble_gap_conn_cancel() (BLE layer may be down)");
}
"""

# --- 5) the platform event header uses PacketBuffer without including it ---
#
# src/platform/ESP32/CHIPDevicePlatformEvent.h declares, inside
# `#ifdef CONFIG_ENABLE_ESP32_BLE_CONTROLLER`, a member
# `chip::System::PacketBuffer * mData;` — but the header never includes
# <system/SystemPacketBuffer.h>, so the type is incomplete at that point.
# Upstream survives because nothing defines CONFIG_ENABLE_ESP32_BLE_CONTROLLER
# there; esp-matter does (the C6 and the S3 run the new ESP32 BLE controller),
# and then every translation unit that pulls the platform event header in
# before PacketBuffer fails to compile:
#
#     CHIPDevicePlatformEvent.h:118:27: error: 'PacketBuffer' in namespace
#     'chip::System' does not name a type
#
# The fix is the obvious one: include the header that declares the class.
PLATFORM_EVENT_H = (ROOT / "connectedhomeip/connectedhomeip/config/esp32/third_party/"
                    "connectedhomeip/src/platform/ESP32/CHIPDevicePlatformEvent.h")
PACKETBUF_OLD = "#include <esp_event.h>\n"
PACKETBUF_NEW = "#include <esp_event.h>\n#include <system/SystemPacketBuffer.h>\n"


# --- 6) the read command drags the chip-tool data-model logger into the image -
#
# esp_matter_controller_read_command.cpp prints every attribute it receives with
# DataModelLogger::LogAttribute/LogEvent (and dumps the events with
# DataModelLogger::LogEvent). That logger is the chip-tool's zap-generated
# logging for *every* cluster in the spec: linking the read command — which the
# brain needs to learn what a commissioned node has — pulls in
# DataModelLogger.cpp.obj plus EntryToText.cpp.obj, ~420 KB of code the brain
# never runs. Without them the Matter build fits the existing 0x1F0000 app slots
# (2.03 MB); with them it overflows by 365 KB.
#
# The brain renders the TLV itself (main.cpp: matter_log_attribute), and the
# caller's own callback still receives the raw reader, so the logger's output is
# redundant here: drop the two calls (and the include) and leave the callback
# path untouched.
READ_CMD = ROOT / "components/esp_matter_controller/commands/esp_matter_controller_read_command.cpp"
# The subscribe command carries the same include and the same two calls. The brain links it
# as soon as it subscribes to a node's attributes, so leaving it unpatched would pull the
# logger (and its ~420 KB) straight back into the image.
SUBSCRIBE_CMD = ROOT / "components/esp_matter_controller/commands/esp_matter_controller_subscribe_command.cpp"
DML_INCLUDE_OLD = "#include <commands/clusters/DataModelLogger.h>\n"
DML_INCLUDE_NEW = ("// keystone: DataModelLogger left out (it links ~420 KB of chip-tool logging);\n"
                   "// see scripts/matter-patches.py\n")
DML_ATTR_OLD = "    error = DataModelLogger::LogAttribute(path, data);\n"
DML_ATTR_NEW = "    error = CHIP_NO_ERROR;  // keystone: see scripts/matter-patches.py\n"
DML_EVENT_OLD = "        error = DataModelLogger::LogEvent(event_header, data);\n"
DML_EVENT_NEW = "        error = CHIP_NO_ERROR;  // keystone: see scripts/matter-patches.py\n"


# --- 7) only the clusters the brain actually talks to ----------------------
#
# CHIP's generated cluster-objects.cpp includes the implementation of *every*
# cluster in the Matter spec (Attributes/Commands/Events/Structs .ipp). That is
# ~240 KB of flash for clusters the hub never touches — the brain is a
# commissioner: it reads the Descriptor of a device, identifies it, and talks
# to the fabric.
#
# The cluster list the SDK's own controller path reaches into:
#   - Access Control (CASE), Operational Credentials (the fabric table; the
#     fabric removal reads CurrentFabricIndex through it), Group Key
#     Management, Network Identity Management — the fabric itself;
#   - General Commissioning, Network Commissioning, Administrator Commissioning
#     — commissioning and the multi-admin window;
#   - Icd Management — the sleepy devices;
#   - Time Synchronization, Basic Information — what a device says about itself;
#   - Descriptor, Identify — what the keystone bridge reads and invokes;
#   - Diagnostic Logs, Fixed Label, Unit Testing, Binding — esp_matter's client
#     code reaches into them unconditionally;
#   - the OTA Software Update provider/requestor — esp_matter_controller
#     registers the OTA delegates unconditionally;
#   - Bridged Device Basic Information — the hub's own bridge accessory.
# The few clusters with a single symbol left (a struct the diagnostics code
# names) are kept as well, so nothing the SDK links against disappears.
#
# The patch only drops the #include lines: the header keeps every declaration,
# so the code still compiles, and the linker drops whatever was never used.
CLUSTER_OBJECTS_CPP = (ROOT / "connectedhomeip/connectedhomeip/zzz_generated/app-common/"
                       "app-common/zap-generated/cluster-objects.cpp")
KEEP_CLUSTERS = {
    "AccessControl",
    "AdministratorCommissioning",
    "AudioOutput",
    "BasicInformation",
    "Binding",
    "BridgedDeviceBasicInformation",
    "CameraAvStreamManagement",
    "CommissionerControl",
    "CommodityTariff",
    "Descriptor",
    "DiagnosticLogs",
    "EnergyEvse",
    "EthernetNetworkDiagnostics",
    "FixedLabel",
    "GeneralCommissioning",
    "GeneralDiagnostics",
    "GroupKeyManagement",
    "IcdManagement",
    "Identify",
    "JointFabricAdministrator",
    "NetworkCommissioning",
    "NetworkIdentityManagement",
    "OperationalCredentials",
    "OtaSoftwareUpdateProvider",
    "OtaSoftwareUpdateRequestor",
    "TimeSynchronization",
    "UnitTesting",
    "WiFiNetworkDiagnostics",
}


def prune_clusters():
    """Drop the generated cluster implementations the controller never uses."""
    # The commissioner apps need them (they read descriptors), but not all of
    # them: the co-processor's commissioner image runs the same CHIP controller
    # and must fit its OTA slot, so it prunes with the same list.
    if APP not in CTRL_APPS and not COMMISSIONER_MODE:
        print("  skip  cluster objects: only the commissioner apps need them")
        return
    if not CLUSTER_OBJECTS_CPP.exists():
        raise SystemExit(f"  FAIL  cluster objects: {CLUSTER_OBJECTS_CPP} not found")
    text = CLUSTER_OBJECTS_CPP.read_text(encoding="utf-8")
    lines = text.splitlines(keepends=True)
    kept, dropped = [], 0
    for line in lines:
        stripped = line.strip()
        if stripped.startswith("#include <clusters/"):
            name = stripped[len("#include <clusters/"):].split("/")[0]
            if name not in KEEP_CLUSTERS:
                dropped += 1
                continue
        kept.append(line)
    if dropped == 0:
        print("  skip  cluster objects: already pruned")
        return
    CLUSTER_OBJECTS_CPP.write_text("".join(kept), encoding="utf-8")
    print(f"  patch cluster objects: dropped {dropped} cluster include(s)")


def patch(path, old, new, what, apps=ALL):
    if APP not in apps:
        print(f"  skip  {what} (not needed by {APP})")
        return
    text = path.read_text(encoding="utf-8")
    if new in text:
        print(f"  skip  {what} (already patched)")
        return
    if old not in text:
        raise SystemExit(f"  FAIL  {what}: expected text not found in {path}")
    if text.count(old) != 1:
        raise SystemExit(f"  FAIL  {what}: expected text is not unique in {path}")
    path.write_text(text.replace(old, new), encoding="utf-8")
    print(f"  patch {what}")


def main():
    print(f"== patching esp-matter sources in {ROOT} for {APP}")
    patch(PAIRING_CMD, PEER_OLD, PEER_NEW, "pairing command: using chip::Transport::PeerAddress", CTRL_APPS + (BRIDGE,))
    patch(CLIENT_HDR, PSRAM_OLD, PSRAM_NEW, "controller header: include esp_attr.h", CTRL_APPS)
    patch(CLIENT_HDR, SINGLE_OLD, SINGLE_NEW, "controller header: singleton in PSRAM", CTRL_APPS)
    patch(NIMBLE_CPP, MTU_OLD, MTU_NEW, "nimble backend: survive a failed MTU exchange", CTRL_APPS + (BRIDGE,))
    patch(NIMBLE_CPP, CANCEL_OLD, CANCEL_NEW, "nimble backend: no ble_gap_conn_cancel on a dead host", CTRL_APPS + (BRIDGE,))
    patch(SCANNER_CPP, SCAN_ADV_OLD, SCAN_ADV_NEW, "BLE scanner: log the advertisement at INFO", CTRL_APPS + (BRIDGE,))
    patch(SCANNER_CPP, SCAN_DONE_OLD, SCAN_DONE_NEW, "BLE scanner: report the end of the scan window", CTRL_APPS + (BRIDGE,))
    patch(SCANNER_CPP, SCAN_START_OLD, SCAN_START_NEW, "BLE scanner: log the start of the scan", CTRL_APPS + (BRIDGE,))
    patch(NIMBLE_CPP, BLE_INIT_OLD, BLE_INIT_NEW, "nimble backend: say that the BLE layer came up", CTRL_APPS + (BRIDGE,))
    patch(PLATFORM_EVENT_H, PACKETBUF_OLD, PACKETBUF_NEW, "platform event header: include system/SystemPacketBuffer.h")
    patch(READ_CMD, DML_INCLUDE_OLD, DML_INCLUDE_NEW, "read command: no DataModelLogger include", CTRL_APPS + (BRIDGE,))
    patch(READ_CMD, DML_ATTR_OLD, DML_ATTR_NEW, "read command: no DataModelLogger::LogAttribute", CTRL_APPS + (BRIDGE,))
    patch(READ_CMD, DML_EVENT_OLD, DML_EVENT_NEW, "read command: no DataModelLogger::LogEvent", CTRL_APPS + (BRIDGE,))
    patch(SUBSCRIBE_CMD, DML_INCLUDE_OLD, DML_INCLUDE_NEW, "subscribe command: no DataModelLogger include", CTRL_APPS + (BRIDGE,))
    patch(SUBSCRIBE_CMD, DML_ATTR_OLD, DML_ATTR_NEW, "subscribe command: no DataModelLogger::LogAttribute", CTRL_APPS + (BRIDGE,))
    patch(SUBSCRIBE_CMD, DML_EVENT_OLD, DML_EVENT_NEW, "subscribe command: no DataModelLogger::LogEvent", CTRL_APPS + (BRIDGE,))
    prune_clusters()


if __name__ == "__main__":
    main()
