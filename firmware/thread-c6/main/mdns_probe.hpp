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
//   * the responder: is the mDNS server up, is the PCB enabled on the
//     backbone, which services does it hold;
//   * the SRP server: did the mesh device ever register its record with us,
//     and did we forward it into the responder.
//
// The OpenThread part is read through the public OT API (the SRP server's
// host and service tables), so no OpenThread internals are touched.
#pragma once

namespace mdns_probe {

// Print the state of the mDNS responder and of the Thread SRP server.
// Returns 0 when both halves look usable.
int print();

}  // namespace mdns_probe
