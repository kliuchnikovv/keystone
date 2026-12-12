/*
 * The OpenThread configuration of the *commissioner's* image.
 *
 * The commissioner is an ordinary node of the Thread network — it has no
 * Border Router, no backbone and no Wi-Fi (the BR needs a backbone interface,
 * and the Wi-Fi stack is ~0.7 MB that the 1.875 MB slot cannot afford).
 *
 * But it does need the SRP server and the DNS-SD server, and that is why this
 * file exists:
 *
 *   * the CHIP commissioner resolves a device's operational address with an
 *     mDNS query for "<node-id>._matter._tcp.local", and it sends that query
 *     over the Thread transport (CHIP's Resolver_ImplMinimalMdns broadcasts
 *     it through the UDP endpoint manager);
 *   * the answer has to come from somebody in the mesh, and the only one who
 *     can answer is a DNS-SD server — which in Thread is part of OpenThread's
 *     SRP server;
 *   * the IDF ties both servers to CONFIG_OPENTHREAD_BORDER_ROUTER: one flag
 *     turns on three unrelated things (the servers, the border routing and
 *     the backbone glue).
 *
 * Inside OpenThread they ARE unrelated: the SRP server mentions the border
 * router in exactly one place — the auto-enable mode in
 * core/net/srp_server.cpp — and the DNS-SD server does not mention it at all.
 * So the commissioner's image can have both servers without the BR: no Wi-Fi,
 * no border routing, no OMR prefix — and the SRP server still holds the Thread
 * devices' _matter._tcp records, and the DNS-SD server still answers the
 * commissioner's mDNS query.
 *
 * The IDF's own header (openthread-core-esp32x-ftd-config.h) defines these two
 * only inside its `#if CONFIG_OPENTHREAD_BORDER_ROUTER` block, and it guards
 * them with #ifndef — so defining them here (the custom header is included
 * first) is enough, and in the server image the IDF's definitions are the
 * ones that count.
 */
#pragma once

#include "esp_ot_custom_config.h"

/*
 * ECDSA is required by the SRP server (core/net/srp_server.hpp refuses to
 * compile without it: "OPENTHREAD_CONFIG_ECDSA_ENABLE is required for
 * OPENTHREAD_CONFIG_SRP_SERVER_ENABLE"). The IDF's own header turns it on —
 * but *after* this one (the custom header is included first, and the checks
 * in the OpenThread sources run at their point of use), so it has to be set
 * here too.
 */
#define OPENTHREAD_CONFIG_ECDSA_ENABLE 1

#define OPENTHREAD_CONFIG_SRP_SERVER_ENABLE 1
#define OPENTHREAD_CONFIG_DNSSD_SERVER_ENABLE 1

/*
 * CHIP's platform DNS-SD (src/platform/ESP32/DnssdImpl.cpp) delegates to
 * OpenThreadDnssdImpl, which in turn calls otDnsClientResolveService() and
 * otSrpClient*(). Both are gated at compile time by OpenThread defines.
 * The IDF's own header (openthread-core-esp32x-ftd-config.h) turns them on
 * from Kconfig:
 *
 *   #define OPENTHREAD_CONFIG_DNS_CLIENT_ENABLE CONFIG_OPENTHREAD_DNS_CLIENT
 *   #define OPENTHREAD_CONFIG_SRP_CLIENT_ENABLE CONFIG_OPENTHREAD_SRP_CLIENT
 *
 * and guards them with "#if defined(FOO) && !(FOO == CONFIG_FOO) #error" — so
 * redefining them in this header makes the build fail. Setting the Kconfig
 * values (CONFIG_OPENTHREAD_DNS_CLIENT=y and CONFIG_OPENTHREAD_SRP_CLIENT=y
 * in sdkconfig.defaults.commissioner) is what turns them on; do NOT set
 * them again here.
 */
