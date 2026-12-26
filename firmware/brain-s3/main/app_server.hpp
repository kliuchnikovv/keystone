// App protocol transport on the brain (docs/app-protocol.md): an esp_http_server
// WebSocket endpoint at /ws. It owns sockets, the handshake (token, lockout, client
// cap, hello timeout) and frame I/O, and nothing else: it never touches core
// objects. Decoded commands reach the main loop through next(); everything the main
// loop wants to say goes out through send()/broadcast(), which hand the frame to the
// server task (all socket writes happen there, so they are serialized).
//
// Two modes, one server at a time (heap): wss:// on port 8443 when the firmware carries a
// TLS identity (scripts/gen-hub-cert.sh) and plain ws:// on 8080 otherwise or when plain
// is forced for development.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/app_protocol.hpp"
#include "core/crypto.hpp"
#include "core/device_keys.hpp"

namespace appsrv {

inline constexpr std::size_t kMaxClients = 3;  // authenticated; heap budget, see the spec

// What the server task hands to the main loop.
struct Inbound {
  enum class Kind : std::uint8_t {
    Connected,  // a client finished the handshake: send it the snapshot
    Cmd,        // a (syntactically valid) command
    Req,        // a management request: `text` is its raw JSON frame
    Pending,    // an unknown device finished the handshake and is asking to be let in
  };
  Kind kind;
  int fd;
  // The client authenticated with the setup code (core/setup_mode.hpp), not the token: it only gets
  // `wifi.scan` and `setup.apply`, no snapshot and no events.
  bool setup_only;
  // Pending only: a phone or a browser, as the device said in its hello. The
  // hub cannot tell from a key; it matters because the person deciding is
  // looking at a list and needs to recognise the thing in their hand.
  /** The device list changed (a `last_seen` was recorded): the main loop owns NVS. */
  bool devices_touched = false;
  core::DeviceKind kind_of_device;
  std::int32_t id;
  std::int64_t entity;
  std::int64_t attr;
  core::app::Scalar value;
  // Req only: a malloc'd copy of the frame (the main loop parses it, then free()s it).
  char* text;
  std::size_t len;
  // Whose device key opened this channel (Connected only; all zeros on the
  // legacy token path). This is the identity the main loop names in the event
  // log and matches against the allowed list.
  std::uint8_t peer_pub[32];
};

// Fills the `welcome` hub object; called in the server task. Strings must stay valid
// until the next call.
using HubInfoFn = void (*)(core::app::HubInfo& out);

enum class Mode : std::uint8_t { Stopped, Tls, Plain };

// True if this firmware embeds a TLS identity.
bool tls_available();
// SHA-256 of the embedded certificate as "AA:BB:…" (what apps pin), or "" without TLS.
const char* cert_fingerprint();

// Start (or restart with a new token) the server. Token: 8..64 characters, or null/empty for "no token yet"
// (then only a setup-code client can get in, see set_setup_code). TLS is used when available unless
// `force_plain` asks for ws:// (development only).
bool start(const char* token, HubInfoFn info, bool force_plain = false);
// The code a client may use instead of the token while the hub's setup access point is up (null = off).
// Takes effect for new connections; one that is already in stays until it closes.
void set_setup_code(const char* code);
Mode mode();
void stop();
bool running();

// The hub's own channel key, the responder's static key in the Noise handshake
// (design doc §5.1). Without it the socket cannot speak Noise and refuses every
// sealed frame. Set it before start().
void set_identity(const core::crypto::X25519Key& priv, const core::crypto::X25519Key& pub);

// Who may open a channel. The server only READS this table; the main loop owns
// it, saves it and edits it. A null pointer means nobody is allowed yet, which
// is how a brand-new hub starts.
// The table itself stays in main.cpp; the server holds the pointer and is the
// only one allowed to touch it from here on, so reads and writes share a lock.
void set_allowed(core::DeviceKeys* keys);

// Accept the old unsealed token path from a hub that already has device keys.
// Off by default: a debugging escape, not a fallback (design doc §12). A hub
// with no device keys at all accepts it regardless — that is how the first
// phone is enrolled, and there is nothing to protect yet.
void set_legacy_token_allowed(bool on);

// Whether this hub has ever had a device enrolled. "Nobody is allowed" and
// "nobody was ever enrolled" are different: a fresh hub lets the first phone
// in over clear text (there is no other way to enrol it), a hub whose last
// phone was revoked — or whose list came back damaged — must not.
void set_enrolled(bool ever);

// The device list is read by the server task on every handshake and written by
// the main loop, so every change goes through these: they take the same mutex
// the reads take. Each returns whether the table changed.
bool allow_device(const std::uint8_t pub[32], const char* name, core::DeviceKind kind,
                  std::uint32_t now_s);

// Approve the one phone waiting to be let in, by the fingerprint the app was
// shown. The key comes from the waiting request, never from the frame: a client
// that could hand over a key would be choosing what the hub trusts, where naming
// the request can only approve the phone the hub is already talking to.
// Returns false when nothing is waiting, when the window has closed, or when the
// fingerprint names something else — all of which are "not found" to the caller.
/* The waiting phone's clock is this server's own uptime, not the wall clock:
   the ten-minute window is a duration, and a hub whose clock jumps when SNTP
   lands must not lose the request somebody is looking at. Callers pass no time
   at all, so the two sides cannot disagree about which clock it is — they did,
   and the queue was then unreachable on any hub with a set clock. `now_s` here
   is the wall-clock second recorded as the device's `added_at`/`last_seen`,
   which the app shows as a date. */
bool approve_pending(const char* fingerprint, const char* name, std::uint32_t now_s,
                     std::uint8_t out_key[32]);

// What is waiting, for the snapshot. False when nothing is.
bool pending_device(char fingerprint[20], core::DeviceKind& kind);

// Revoking also closes the sockets of that device, right now. A revoked phone
// that keeps its channel until it happens to send something is not revoked.
bool revoke_device(const std::uint8_t pub[32]);

// Reading the table, under the same lock. save_devices returns the blob size.
std::size_t save_devices(std::uint8_t* out, std::size_t cap);
std::size_t device_count();
bool device_at(std::size_t i, core::DeviceKey& out);

// The key of the device on this socket, or false when it is not sealed.
/** Whether this session is a device the hub allows right now (see the .cpp). */
bool is_allowed_device(int fd);
/** Whether this hub has ever had a device enrolled, damaged list or not. */
bool enrolled();
bool device_of(int fd, std::uint8_t out[32]);

// Main loop side.
bool next(Inbound& out);                              // non-blocking
void send(int fd, const char* data, std::size_t len);  // async; may drop a stuck client
void broadcast(const char* data, std::size_t len);     // to every authenticated client
void close_client(int fd);
void tick(std::uint32_t now_ms);                       // handshake timeouts
std::size_t client_count();                            // authenticated clients
int port();

}  // namespace appsrv
