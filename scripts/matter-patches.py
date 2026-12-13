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

# --- 11) the DNS-SD server must also answer on the mDNS port -----------------
#
# The CHIP commissioner resolves a device's operational address with an mDNS
# query for "<node-id>._matter._tcp.local", and CHIP's own minimal mDNS sends
# that query to **UDP 5353** (src/lib/dnssd/minimal_mdns/Server.cpp:
# kMdnsPort = 5353 — the mDNS port of RFC 6762).
#
# OpenThread's DNS-SD server, on the other hand, binds **UDP 53**
# (OPENTHREAD_CONFIG_DNSSD_SERVER_PORT): in Thread the DNS-SD server is a DNS
# server, and the SRP server (which receives the devices' registrations) lives
# on 53535 and shares that socket. So the query went to 5353, nothing was
# listening there, and the commissioning died at "FindOperationalForStayActive"
# with a 31-second "Timeout waiting for mDNS resolution".
#
# The port cannot simply be changed: 53535 is published in the Thread network
# data (that is how a device finds the SRP server), and 53 is the DNS port
# that the Thread DNS client uses.
#
# So the DNS-SD server gets a *second* socket, on 5353, feeding the same
# handler. A query that arrives on either port is then answered the same way,
# and the SRP server's registrations (which the DNS-SD server holds — it is
# the one that answers for them) are reachable over mDNS too.
# The OpenThread sources that are actually compiled come from the IDF's own
# openthread component (components/openthread/openthread), not from esp-matter's
# copy — the two are identical (verified with diff), but only the IDF one ends
# up in the image. So the patch has to go there.
DNSSD_SERVER_CPP = Path("/opt/espressif/esp-idf/components/openthread/openthread/"
                        "src/core/net/dnssd_server.cpp")
# The ESP-IDF glue that connects lwIP's "ot" netif to the OpenThread stack.
OT_GLUE_C = Path("/opt/espressif/esp-idf/components/openthread/src/"
                 "esp_openthread_netif_glue.c")
DNSSD_NETIF_CPP = Path("/opt/espressif/esp-idf/components/openthread/openthread/"
                       "src/core/thread/thread_netif.cpp")
# The config header the OpenThread core is built with: the DNS-SD server's
# port is a compile-time constant there.
DNSSD_CONFIG_H = Path("/opt/espressif/esp-idf/components/openthread/openthread/"
                      "src/core/config/dnssd_server.h")
DNSSD_SOCK_OLD = """    SuccessOrExit(error = mSocket.Open(kBindUnspecifiedNetif ? Ip6::kNetifUnspecified : Ip6::kNetifThreadInternal));
    SuccessOrExit(error = mSocket.Bind(kPort));
"""
DNSSD_INCLUDE_OLD = """#include "dnssd_server.hpp"
"""
DNSSD_INCLUDE_NEW = """#include "dnssd_server.hpp"

// keystone: the diagnostics below print through esp_log_write() directly —
// the OpenThread log path (otPlatLog) does not reach the console here.
#include "esp_log.h"
#include "esp_openthread.h"
"""
DNSSD_START_OLD = """Error Server::Start(void)
{
    Error error = kErrorNone;

    VerifyOrExit(!IsRunning());
"""
DNSSD_START_NEW = """Error Server::Start(void)
{
    Error error = kErrorNone;

    // keystone: say that the DNS-SD server is being started — without this
    // there is no way to tell "the server never started" from "the server
    // started and does not answer".
    esp_log_write(ESP_LOG_INFO, "keystone", "keystone: the DNS-SD server is starting");

    VerifyOrExit(!IsRunning());
"""
DNSSD_SOCK_NEW = """    SuccessOrExit(error = mSocket.Open(kBindUnspecifiedNetif ? Ip6::kNetifUnspecified : Ip6::kNetifThreadInternal));
    SuccessOrExit(error = mSocket.Bind(kPort));

    // keystone: subscribe to the mDNS multicast address, so that the queries
    // of the CHIP commissioner (which are sent to FF02::FB) reach us.
    //
    // OpenThread delivers a multicast to the local sockets only for the
    // addresses somebody subscribed to, and it subscribes to the realm-local
    // all-nodes and all-routers addresses and to nothing else. Without this
    // the query was dropped silently and the commissioning died waiting for an
    // answer that had never been delivered.
    //
    // kPort is now the mDNS port (5353) — see the DNSSD_PORT patch in
    // dnssd_server.h. The DNS port (53) is gone: the commissioner image has no
    // DNS client, and the SRP server keeps its own socket on 53535.
    {
        // "ff02::fb" — the mDNS multicast address.
        static const uint8_t kMdnsAddressBytes[] = { 0xff, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
                                                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfb };
        Ip6::Address mdnsAddress;
        mdnsAddress.InitFrom(kMdnsAddressBytes);
        error = Get<Ip6::Netif>().SubscribeExternalMulticast(mdnsAddress);
        if (error != kErrorNone)
        {
            esp_log_write(ESP_LOG_WARN, "keystone", "keystone: could not subscribe to ff02::fb (%d)", error);
        }
        else
        {
            esp_log_write(ESP_LOG_INFO, "keystone", "keystone: subscribed to ff02::fb — the mDNS queries of the mesh reach us");
        }
    }
    esp_log_write(ESP_LOG_INFO, "keystone", "keystone: the DNS-SD server listens on the mDNS port %u", static_cast<unsigned>(kPort));
"""
DNSSD_RECV_OLD = """    Request request;

#if OPENTHREAD_CONFIG_SRP_SERVER_ENABLE"""
DNSSD_RECV_NEW = """    Request request;

    // keystone: say that a query arrived on the mDNS port — without this there
    // is no way to tell "the query never came" from "the query came and the
    // answer was wrong". LogWarn, not LogInfo: see the note in Start().
    esp_log_write(ESP_LOG_INFO, "keystone", "keystone: a query arrived (from port %u)", aMessageInfo.GetPeerPort());

#if OPENTHREAD_CONFIG_SRP_SERVER_ENABLE"""
DNSSD_NETIF_INCLUDE_OLD = """#include "thread_netif.hpp"
"""
DNSSD_NETIF_INCLUDE_NEW = """#include "thread_netif.hpp"

// keystone: the diagnostic below prints through esp_log_write() directly.
#include "esp_log.h"
#include "esp_openthread.h"
"""
DNSSD_NETIF_OLD = """#if OPENTHREAD_CONFIG_DNSSD_SERVER_ENABLE
    IgnoreError(Get<Dns::ServiceDiscovery::Server>().Start());
#endif
"""
DNSSD_NETIF_NEW = """#if OPENTHREAD_CONFIG_DNSSD_SERVER_ENABLE
    {
        // keystone: say whether the DNS-SD server came up — without this there
        // is no way to tell "the server never started" from "the server
        // started and does not answer".
        Error dnssdError = Get<Dns::ServiceDiscovery::Server>().Start();
        esp_log_write(ESP_LOG_INFO, "keystone", "keystone: the DNS-SD server start returned %d", dnssdError);
    }
#endif
"""
DNSSD_PORT_OLD = """#define OPENTHREAD_CONFIG_DNSSD_SERVER_PORT 53
"""
DNSSD_PORT_NEW = """// keystone: the mDNS port (5353), not the DNS port (53).
//
// The CHIP commissioner resolves a device's operational address with an mDNS
// query ("<node-id>._matter._tcp.local"), and CHIP's minimal mDNS sends it to
// UDP 5353 — the mDNS port of RFC 6762. This server binds the DNS port (53),
// so the query had nobody to talk to and the commissioning died at
// "FindOperationalForStayActive" with a 31-second "Timeout waiting for mDNS
// resolution".
//
// The port cannot be shared: the SRP server (which receives the devices'
// registrations) lives on 53535 and publishes that port in the Thread network
// data, and the Thread DNS client uses 53. So the DNS-SD server moves to the
// mDNS port instead — the commissioner's image has no DNS client to speak of,
// and the SRP server keeps its own socket.
#define OPENTHREAD_CONFIG_DNSSD_SERVER_PORT 5353

// keystone: and bind it to the unspecified interface, so that the socket uses
// the *platform* UDP (lwIP) instead of the Thread-internal one.
//
// The distinction matters: a socket on the Thread-internal interface never
// goes through lwIP, and CHIP's mDNS lives in lwIP — so the query and the
// server were in two different segments and the answer could not come back.
// With the unspecified interface the socket goes through lwIP, the same path
// the CHIP query takes, and the two meet.
#define OPENTHREAD_CONFIG_DNSSD_SERVER_BIND_UNSPECIFIED_NETIF 1
"""
# --- 12) the commissioner must ask in the Thread DNS-SD domain --------------
#
# The CHIP commissioner resolves a device's operational address with an mDNS
# query for "<node-id>._matter._tcp.local" (CHIP's ServiceNaming.h:
# kLocalDomain = "local"), and the answer comes from the DNS-SD server.
#
# In the LAN that is right — "local" is the mDNS domain. In a Thread network
# it is wrong: the Thread DNS-SD server keeps its records in the domain
# "default.service.arpa." (the SRP server's domain), and it matches the query
# name exactly (core/net/dnssd_server.cpp: Name::CompareName against the
# host's full name "<node-id>.default.service.arpa."). So the query for
# "<node-id>._matter._tcp.local" matched nothing, and the commissioning died at
# "FindOperationalForStayActive" with a 31-second "Timeout waiting for mDNS
# resolution".
#
# The instance name matters too: the SRP server holds the service under
# "<node-id>._matter._tcp.default.service.arpa." (the type is part of the
# instance name), so the query has to carry the type as well — which the
# original code does.
#
# This file is compiled only when CHIP uses its minimal mDNS
# (src/lib/dnssd/BUILD.gn: "if (chip_mdns_minimal)"), and the minimal mDNS is
# only used in the commissioner's image (the server image uses the platform
# mDNS, where "local" is the right domain and the LAN is the right place).
# So the patch cannot affect the server image.
CHIP_RESOLVER_CPP = (ROOT / "connectedhomeip/connectedhomeip/src/lib/dnssd/"
                    "Resolver_ImplMinimalMdns.cpp")
CHIP_DOMAIN_OLD = """    const char * instanceQName[] = { nameBuffer, kOperationalServiceName, kOperationalProtocol, kLocalDomain };
"""
CHIP_DOMAIN_NEW = """    // keystone: the Thread DNS-SD domain, not the LAN one.
    //
    // In a Thread network the DNS-SD server keeps its records in
    // "default.service.arpa." (the SRP server's domain) and matches the query
    // name exactly, so a query in the LAN domain ("local") finds nothing and
    // the commissioner waits for an answer that will never come.
    //
    // The domain must be ***three*** labels — "default", "service", "arpa" —
    // not one "default.service.arpa." string: DNS encodes each label as
    // `len` + `bytes`, and WriteQName uses strlen() on the array entry, so a
    // single 21-byte string would go on the wire as one label of length 21
    // (with dots inside), which no DNS parser accepts (RFC 1035 §2.3.1).
    //
    // This file is compiled only when CHIP uses its minimal mDNS, which is
    // only the case in the commissioner's image — the server image uses the
    // platform mDNS over the LAN, where "local" is the right domain.
    const char * instanceQName[] = { nameBuffer, kOperationalServiceName, kOperationalProtocol,
                                     kThreadDnsSdDomain1, kThreadDnsSdDomain2, kThreadDnsSdDomain3 };
"""
CHIP_DOMAIN_CONST_OLD = """constexpr size_t kMdnsMaxPacketSize = 1024;
constexpr uint16_t kMdnsPort        = 5353;
"""
CHIP_DOMAIN_CONST_NEW = """constexpr size_t kMdnsMaxPacketSize = 1024;
constexpr uint16_t kMdnsPort        = 5353;

// keystone: the Thread DNS-SD domain (the SRP server's domain), three labels.
//
// The LAN mDNS domain is "local" (kLocalDomain in ServiceNaming.h), and in
// the LAN it is the right one — but the Thread DNS-SD server keeps its
// records in "default.service.arpa." and matches the query name exactly, so
// a query in the LAN domain finds nothing. The domain has to be sent as
// three separate labels (not one "default.service.arpa." string): DNS
// serialises each label as `len` + `bytes`, and a label cannot contain dots.
constexpr char kThreadDnsSdDomain1[] = "default";
constexpr char kThreadDnsSdDomain2[] = "service";
constexpr char kThreadDnsSdDomain3[] = "arpa";
"""

# --- 12b) The ANSWER parser must look for the Thread DNS-SD domain too ------
#
# IncrementalResolve.cpp holds the suffix the parser matches against when it
# reads incoming SRV/PTR/TXT answers: kOperationalSuffix / kCommissionableSuffix /
# kCommissionerSuffix. Each ends with kLocalDomain — so an answer that comes
# back in "default.service.arpa." (ours, after the BuildQuery patch above) is
# rejected as "a record from a service we are not interested in" and the
# resolver timeouts anyway. Replacing the one-label kLocalDomain with the three
# labels of the Thread DNS-SD domain makes the parser accept the answers the
# OpenThread DnssdServer actually sends.
CHIP_INC_RESOLVE_CPP = (ROOT / "connectedhomeip/connectedhomeip/src/lib/dnssd/"
                        "IncrementalResolve.cpp")
CHIP_INC_RESOLVE_OLD = """constexpr QNamePart kOperationalSuffix[]    = { kOperationalServiceName, kOperationalProtocol, kLocalDomain };
constexpr QNamePart kCommissionableSuffix[] = { kCommissionableServiceName, kCommissionProtocol, kLocalDomain };
constexpr QNamePart kCommissionerSuffix[]   = { kCommissionerServiceName, kCommissionProtocol, kLocalDomain };
"""
CHIP_INC_RESOLVE_NEW = """// keystone: three labels ("default", "service", "arpa"), not the one-label
// "local" — the commissioner queries and receives answers in the Thread
// DNS-SD domain (the SRP server's domain). See Resolver_ImplMinimalMdns.cpp
// (kThreadDnsSdDomain{1,2,3}) and the comment on that patch.
constexpr QNamePart kOperationalSuffix[]    = { kOperationalServiceName, kOperationalProtocol, "default", "service", "arpa" };
constexpr QNamePart kCommissionableSuffix[] = { kCommissionableServiceName, kCommissionProtocol, "default", "service", "arpa" };
constexpr QNamePart kCommissionerSuffix[]   = { kCommissionerServiceName, kCommissionProtocol, "default", "service", "arpa" };
"""

# --- 12b.1) StoredServerName must hold a longer name ----------------------
#
# IncrementalResolve.h caps StoredServerName::mNameBuffer at 64 bytes, enough
# for "<64-bit-instance>._matter._tcp.local." but not for the Thread form
# "<instance>._matter._tcp.default.service.arpa." — the latter serialises to
# ~69 bytes with the added "default"/"service"/"arpa" labels, so the first
# mRecordName.Set() returns CHIP_ERROR_NO_MEMORY (0x0b). Bumping the limit to
# 96 covers the Thread DNS-SD domain with room to spare.
CHIP_INC_RESOLVE_H = (ROOT / "connectedhomeip/connectedhomeip/src/lib/dnssd/"
                      "IncrementalResolve.h")
CHIP_INC_RESOLVE_H_OLD = "    static constexpr size_t kMaxStoredNameLength = 64;"
CHIP_INC_RESOLVE_H_NEW = "    static constexpr size_t kMaxStoredNameLength = 96; // keystone: fits .default.service.arpa."

# --- 12c) The OT DnssdServer must answer via multicast, not unicast ----------
#
# OT's DnssdServer replies to the UDP peer that asked (aMessageInfo.GetPeerAddr()),
# which is CHIP's link-local address on lwIP's "ot" netif. That address is a
# *lwIP* netif address — the OpenThread stack itself has no record of it, so
# otIp6Send() for a unicast destination on that address routes it out over the
# Thread radio looking for an off-device owner, and the answer vanishes from
# the local sockets. The multicast loopback flag (OT_GLUE patch below) only
# helps with multicast packets.
#
# So we make every DnssdServer reply go to the mDNS multicast FF02::FB. The
# minimum-mDNS client listens on it (Server.cpp subscribes to that address),
# and the multicast loopback flag makes OpenThread deliver its own multicast
# back into the lwIP "ot" netif where CHIP picks it up.
OT_DNSSD_SEND_CPP = Path("/opt/espressif/esp-idf/components/openthread/openthread/src/core/net/dnssd_server.cpp")
OT_DNSSD_SEND_OLD = """    mMessage->Write(0, mHeader);

    SuccessOrExit(Get<Server>().mSocket.SendTo(*mMessage, aMessageInfo));
"""
OT_DNSSD_SEND_NEW = """    mMessage->Write(0, mHeader);

    // keystone: reply over multicast so lwIP's "ot" netif (which OT does not
    // know about) receives the answer. See the comment on OT_DNSSD_SEND in
    // scripts/matter-patches.py: unicast to the CHIP peer address never comes
    // back, because OT routes it out over the Thread radio.
    {
        Ip6::MessageInfo mcastInfo = aMessageInfo;
        IgnoreError(mcastInfo.GetPeerAddr().FromString("ff02::fb"));
        mcastInfo.SetPeerPort(5353);
        SuccessOrExit(Get<Server>().mSocket.SendTo(*mMessage, mcastInfo));
    }
"""

# --- 13) the DNS-SD server must hear the mDNS queries of the mesh ----------
#
# The CHIP commissioner resolves a device's operational address with an mDNS
# query and sends it to **FF02::FB** (the mDNS multicast address — CHIP's
# minimal mDNS hardcodes it, src/lib/dnssd/minimal_mdns/Server.cpp:
# BroadcastIpAddresses::Get()). The query travels through lwIP's "ot" netif
# into the OpenThread Thread-internal interface.
#
# And there it stops: OpenThread delivers a multicast to the local sockets
# **only if somebody subscribed to it** (core/net/ip6.cpp: DetermineAction —
# "the device has a sleepy child that is subscribed to the destination
# address"; core/net/netif.cpp: the multicast list). OpenThread subscribes to
# the realm-local all-nodes and all-routers addresses, and to **nothing else** —
# FF02::FB was not in the list, so the query was silently dropped and the
# commissioning died at "FindOperationalForStayActive" with a 31-second
# "Timeout waiting for mDNS resolution".
#
# Subscribing is what `Netif::SubscribeExternalMulticast()` does, and it accepts
# FF02::FB: it only rejects OpenThread's own fixed addresses (the all-routers
# and all-nodes chain). It is done in Start() in dnssd_server.cpp, next to the
# socket open — see DNSSD_SOCK_NEW above.

# The multicast loopback flag: without it OpenThread drops a multicast packet
# that was sent from the Thread interface to the Thread interface — which is
# exactly what the commissioner's mDNS query is (CHIP sends it to FF02::FB
# through lwIP's "ot" netif, and the DNS-SD server of the same chip is the
# one that has to hear it).
OT_GLUE_LOOP_OLD = '''    otMessage *message = otIp6NewMessage(esp_openthread_get_instance(), &settings);
    if (message == NULL) {
        ESP_LOGE(OT_PLAT_LOG_TAG, "Failed to allocate OpenThread message");
        ExitNow(error = ESP_ERR_NO_MEM);
    }

    ot_error = otMessageAppend(message, buffer, len);
'''
OT_GLUE_LOOP_NEW = '''    otMessage *message = otIp6NewMessage(esp_openthread_get_instance(), &settings);
    if (message == NULL) {
        ESP_LOGE(OT_PLAT_LOG_TAG, "Failed to allocate OpenThread message");
        ExitNow(error = ESP_ERR_NO_MEM);
    }

    // keystone: deliver a multicast to the local sockets as well.
    //
    // OpenThread drops a multicast that is sent from the Thread interface to
    // the Thread interface, unless the message carries the multicast loopback
    // flag (core/net/ip6.cpp: "Accept if `MulticastLoop` is enabled"). The
    // flag is off by default, so a query that lwIP's "ot" netif sent to
    // FF02::FB — the mDNS address the CHIP commissioner asks on — never
    // reached the DNS-SD server of the same chip, and the commissioning died
    // at "FindOperationalForStayActive" waiting for an answer that had never
    // been delivered.
    //
    // The flag only matters for multicast destinations; for a unicast one
    // OpenThread ignores it.
    otMessageSetMulticastLoopEnabled(message, true);

    ot_error = otMessageAppend(message, buffer, len);
'''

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


# --- 13) the fallback operational address (Step 2) -------------------------
#
# After the brain reboots, the server image inherits the Matter devices this
# hub commissioned (matter_subscriber.cpp), but its DNS-SD stack lives in the
# LAN domain "local" — Thread devices register in ".default.service.arpa.",
# which the server image's resolver cannot see (the mDNS patches that would
# teach it are commissioner-only, or Apple Home loses the bridge). So the
# commissioner saves each device's operational IPv6 to NVS (core/matter_addr.hpp),
# and the server image feeds it to CHIP as a *fallback*: CHIP still tries
# DNS-SD, and after CHIP_CONFIG_ADDRESS_RESOLVE_FALLBACK_TIMEOUT_SECONDS it
# falls back to the address the hub supplied — the CASE session then opens
# straight on that IPv6.
#
# This feature is gated on CHIP_CONFIG_ENABLE_ADDRESS_RESOLVE_FALLBACK, which
# upstream ships as 0 (off). We enable it for the server image only — the
# commissioner builds its OperationalSessionSetup differently (through
# esp_matter_controller) and does not use the fallback.
CHIP_DEVICE_CONFIG_H = (ROOT /
    "connectedhomeip/connectedhomeip/src/include/platform/CHIPDeviceConfig.h")
FALLBACK_OLD = "#define CHIP_CONFIG_ENABLE_ADDRESS_RESOLVE_FALLBACK 0"
FALLBACK_NEW = ("#define CHIP_CONFIG_ENABLE_ADDRESS_RESOLVE_FALLBACK 1 "
                "// keystone: Step 2 — server image seeds operational address from NVS")

# --- 14) public accessor for the OperationalSessionSetup (Step 2) -----------
#
# The fallback is charged to the session the way CHIP intends it: through the
# `fallbackResolveResult` argument of CASESessionManager::FindOrEstablishSession.
# That overload sets the fallback on the session *before* it starts the DNS-SD
# lookup (CASESessionManager.cpp), so there is no need to reach into the
# session afterwards — which is what the private FindExistingSessionSetup
# accessor of an earlier revision of this plan was for. Nothing to patch here.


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
    # Step 2: the server image feeds the operational address from NVS as a fallback
    # resolve result, so the Thread device is reached without DNS-SD on it. Applied
    # to the server image only — the commissioner's CHIP-controller path does not
    # use the fallback (it talks over BLE first, then has the address in hand).
    if APP == BRIDGE and not COMMISSIONER_MODE:
        patch(CHIP_DEVICE_CONFIG_H, FALLBACK_OLD, FALLBACK_NEW,
              "CHIPDeviceConfig: enable CHIP_CONFIG_ENABLE_ADDRESS_RESOLVE_FALLBACK", (BRIDGE,))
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
    # The DNS-SD server's mDNS port: the CHIP commissioner asks on 5353, and
    # OpenThread's DNS-SD server binds the DNS port (53). The single socket
    # moves to 5353 (DNSSD_PORT patch below); the commissioner image has no
    # DNS client, and the SRP server keeps its own socket on 53535. The
    # ff02::fb subscription happens in Start() next to the socket open.
    #
    # These patches only apply to the commissioner image — the server image's
    # Border Router needs the DNS-SD server on 53, where the Thread DNS clients
    # expect to find it. Gated on COMMISSIONER_MODE (thread-c6 --commissioner)
    # and APP == commissioner-c6.
    if COMMISSIONER_MODE or APP == COMMISSIONER:
        patch(DNSSD_SERVER_CPP, DNSSD_INCLUDE_OLD, DNSSD_INCLUDE_NEW, "DNS-SD server: the esp_log include")
        patch(DNSSD_SERVER_CPP, DNSSD_START_OLD, DNSSD_START_NEW, "DNS-SD server: say that it is starting")
        patch(DNSSD_SERVER_CPP, DNSSD_SOCK_OLD, DNSSD_SOCK_NEW, "DNS-SD server: subscribe to ff02::fb next to the socket open")
        patch(DNSSD_SERVER_CPP, DNSSD_RECV_OLD, DNSSD_RECV_NEW, "DNS-SD server: log the queries that arrive")
        patch(DNSSD_NETIF_CPP, DNSSD_NETIF_INCLUDE_OLD, DNSSD_NETIF_INCLUDE_NEW, "DNS-SD server: the esp_log include")
        patch(DNSSD_NETIF_CPP, DNSSD_NETIF_OLD, DNSSD_NETIF_NEW, "DNS-SD server: say whether it started")
        patch(DNSSD_CONFIG_H, DNSSD_PORT_OLD, DNSSD_PORT_NEW, "DNS-SD server: listen on the mDNS port (5353)")
        # The commissioner must ask in the Thread DNS-SD domain ("default.service.arpa."),
        # not in the LAN one ("local") — see the comment on the patch.
        patch(CHIP_RESOLVER_CPP, CHIP_DOMAIN_CONST_OLD, CHIP_DOMAIN_CONST_NEW, "the resolver: the Thread DNS-SD domain")
        patch(CHIP_RESOLVER_CPP, CHIP_DOMAIN_OLD, CHIP_DOMAIN_NEW, "the resolver: ask in the Thread DNS-SD domain")
        patch(CHIP_INC_RESOLVE_CPP, CHIP_INC_RESOLVE_OLD, CHIP_INC_RESOLVE_NEW, "the answer parser: accept the Thread DNS-SD domain")
        patch(CHIP_INC_RESOLVE_H, CHIP_INC_RESOLVE_H_OLD, CHIP_INC_RESOLVE_H_NEW, "the answer parser: room for the longer name")
        patch(OT_DNSSD_SEND_CPP, OT_DNSSD_SEND_OLD, OT_DNSSD_SEND_NEW, "the ot dnssd server: reply over multicast")
        patch(OT_GLUE_C, OT_GLUE_LOOP_OLD, OT_GLUE_LOOP_NEW, "the ot netif: deliver a multicast to the local sockets")
    prune_clusters()


if __name__ == "__main__":
    main()
