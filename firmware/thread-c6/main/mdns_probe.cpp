// The diagnostic behind the `mdns` console command.
//
// The Border Router is supposed to reflect the Thread devices' SRP records
// onto the LAN, so that the CHIP commissioner can find them with a plain
// mDNS query for "<node-id>._matter._tcp.local" (docs/matter-backlog.md §
// "The last step of the commissioning: the CASE session").
//
// That reflection has two halves, and from the outside they look the same
// ("the device is not found"), so the command prints the state of both:
//
//   * the responder: is the mDNS server up, which services does it hold, and
//     does it see its own name on the LAN;
//   * the SRP server: did the mesh device ever register its record with us,
//     and did we forward it into the responder.
//
// The OpenThread part is read through the public OT API (the SRP server's
// host and service tables), so no OpenThread internals are touched.

#include <stdio.h>

#include <esp_log.h>
#include <esp_netif.h>
#include <esp_openthread.h>
#include <esp_openthread_lock.h>
#include <mdns.h>
#include <openthread/instance.h>
#include <openthread/srp_server.h>

// The private headers of the mDNS component: the service list and the
// responder's state are not reachable through the public API, and they are
// exactly what we need to see (is the responder running at all?).
#include <mdns_private.h>
#include <mdns_responder.h>
#include <mdns_service.h>

#include "mdns_probe.hpp"

namespace {

const char* kTag = "mdns-probe";

const char* srp_state_name(otSrpServerState state) {
  switch (state) {
    case OT_SRP_SERVER_STATE_DISABLED: return "disabled";
    case OT_SRP_SERVER_STATE_STOPPED: return "stopped";
    case OT_SRP_SERVER_STATE_RUNNING: return "running";
  }
  return "?";
}

}  // namespace

namespace mdns_probe {

int print() {
  printf("--- the mDNS responder ---\n");
  if (!mdns_priv_is_server_init()) {
    printf("server: NOT initialised (mdns_init() never ran, or it failed)\n");
    return 1;
  }
  printf("server: up\n");
  char hostname[64] = {0};
  if (mdns_hostname_get(hostname) == ESP_OK) {
    printf("hostname: '%s'\n", hostname);
  } else {
    printf("hostname: none (mdns_hostname_get failed)\n");
  }

  // The services the responder holds. This is the list the LAN sees: an empty
  // one means nothing is published at all.
  int services = 0;
  mdns_priv_service_lock();
  for (mdns_srv_item_t* item = mdns_priv_get_services(); item != nullptr; item = item->next) {
    if (item->service == nullptr) continue;
    printf("  service: %s.%s%s%s port %u\n",
           item->service->instance != nullptr ? item->service->instance : "-",
           item->service->service != nullptr ? item->service->service : "-",
           item->service->proto != nullptr ? item->service->proto : "-",
           item->service->hostname != nullptr ? item->service->hostname : "",
           static_cast<unsigned>(item->service->port));
    ++services;
  }
  mdns_priv_service_unlock();
  if (services == 0) {
    printf("  (no services registered — nothing is published on the LAN)\n");
  }

  // Does the responder see itself? A query for our own hostname that comes
  // back empty means the PCB is not really running: the server is up, but
  // it is not on the wire.
  esp_ip4_addr_t addr{};
  if (mdns_query_a(hostname, 1500, &addr) == ESP_OK) {
    printf("own name resolves to " IPSTR "\n", IP2STR(&addr));
  } else {
    printf("own name does NOT resolve — the responder is not on the wire\n");
  }

  printf("--- the Thread SRP server ---\n");
  otInstance* ot = esp_openthread_get_instance();
  if (ot == nullptr) {
    printf("no OpenThread instance\n");
    return 1;
  }
  esp_openthread_lock_acquire(portMAX_DELAY);
  printf("state: %s, domain '%s'\n", srp_state_name(otSrpServerGetState(ot)),
         otSrpServerGetDomain(ot) != nullptr ? otSrpServerGetDomain(ot) : "?");

  // The hosts the mesh registered with us, and their services. A device that
  // joined the Thread network registers its own _matter._tcp here; if this
  // list is empty, the device never talked to our SRP server at all.
  int hosts = 0;
  int srp_services = 0;
  const otSrpServerHost* host = nullptr;
  while ((host = otSrpServerGetNextHost(ot, host)) != nullptr) {
    ++hosts;
    printf("  host: %s\n", otSrpServerHostGetFullName(host) != nullptr
                               ? otSrpServerHostGetFullName(host) : "?");
    const otSrpServerService* service = nullptr;
    while ((service = otSrpServerHostGetNextService(host, service)) != nullptr) {
      ++srp_services;
      printf("    service: %s.%s port %u\n",
             otSrpServerServiceGetInstanceName(service) != nullptr
                 ? otSrpServerServiceGetInstanceName(service) : "-",
             otSrpServerServiceGetServiceName(service) != nullptr
                 ? otSrpServerServiceGetServiceName(service) : "-",
             static_cast<unsigned>(otSrpServerServiceGetPort(service)));
    }
  }
  esp_openthread_lock_release();
  if (hosts == 0) {
    printf("  (no hosts registered — no device has registered with our SRP server)\n");
  }
  if (srp_services == 0) {
    printf("  (no services registered — nothing to reflect onto the LAN)\n");
  }

  ESP_LOGI(kTag, "hosts=%d srp services=%d mdns services=%d", hosts, srp_services, services);
  return 0;
}

}  // namespace mdns_probe
