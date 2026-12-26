// BLE-based first-time setup — the host-testable part.
//
// In setup mode the hub exposes a small GATT service. Payloads are JSON (we already
// have core::JsonWriter / BasicJsonReader), so the wire format is identical to the
// WSS/app-protocol path and the two can share validation (ssid/password/token).
//
// This file is the codec only: build the response frames, parse the request frames,
// validate the values. The brain-side NimBLE glue is elsewhere.
//
// Characteristics (see docs/ble-onboarding.md):
//
//   info      READ               HubInfo:   {model, fw, mac, name, fp}
//   wifi_scan WRITE + NOTIFY     request:   {"op":"scan"}
//                                frame:     {"frame":N, "last":bool, "nets":[{ssid,rssi,sec}, ...]}
//   apply     WRITE + NOTIFY     request:   {"ssid","password","token"}
//                                reply:     {"state":"joining"}
//                                           {"state":"ok","ip":"...","name":"..."}
//                                           {"state":"failed","error":"..."}
//   abort     WRITE              empty
//
// We nibble the Wi-Fi scan results into BLE-sized frames (default BLE MTU - headroom).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "core/app_requests.hpp"  // token_valid, kMaxToken, Outcome, Err
#include "core/json.hpp"
#include "core/wifi_policy.hpp"

namespace core::app::ble {

using core::app::Err;
using core::app::kMaxToken;
using core::app::Outcome;
using core::app::token_valid;

// Default GATT MTU after our negotiation (247) minus ATT-header and small headroom.
// A frame that fits comfortably in one notify is kFrameBudget bytes of JSON.
inline constexpr std::size_t kFrameBudget = 220;

/** Values written into the `info` characteristic. All strings NUL-terminated.
 *  `fp` empty is allowed (firmware without a TLS identity, dev builds). */
struct HubInfo {
  const char* model = "keystone";
  const char* fw = "";
  const char* mac = "";       // "AA:BB:CC:DD:EE:FF"
  const char* name = "";      // "Keystone-EEFF" — same SSID the AP uses
  const char* fp = "";        // SHA-256 of the TLS cert, "AA:BB:...", or empty
  const char* ssid = "";      // Current Wi-Fi SSID if already connected, or empty
  // The hub's Noise channel key as 64 hex characters, or empty. Bluetooth is
  // one of the two places a phone first meets a hub, and in IK it cannot start
  // a handshake without this key (design doc §5.1).
  const char* hub_key = "";
};

/** One row in a `wifi_scan` NOTIFY. `rssi` in dBm, usually negative. `sec` is one of
 *  "open", "wep", "wpa", "wpa2", "wpa3" (what we show in the UI; the hub itself only
 *  cares at `apply` time). */
struct Network {
  const char* ssid = "";
  int rssi = 0;
  const char* sec = "";
};

/** Serialise HubInfo into `buf` as one JSON object. Returns bytes written (without the NUL)
 *  or 0 on overflow / malformed input. */
inline std::size_t write_info(const HubInfo& i, char* buf, std::size_t cap) noexcept {
  JsonWriter w(buf, cap);
  w.begin_object()
      .kv("model", i.model != nullptr ? i.model : "")
      .kv("fw", i.fw != nullptr ? i.fw : "")
      .kv("mac", i.mac != nullptr ? i.mac : "")
      .kv("name", i.name != nullptr ? i.name : "")
      .kv("fp", i.fp != nullptr ? i.fp : "");
  if (i.ssid != nullptr && i.ssid[0] != '\0') w.kv("ssid", i.ssid);
  if (i.hub_key != nullptr && i.hub_key[0] != '\0') w.kv("hub_key", i.hub_key);
  w.end_object();
  return w.ok() ? w.size() : 0;
}

/** Validate a `wifi_scan` request: must be an object `{"op":"scan"}` and nothing else.
 *  We accept unknown extra keys for forward compatibility; `op` must equal "scan". */
template <typename Reader>
Outcome parse_scan_request(const Reader& r) noexcept {
  const int root = r.root();
  if (root < 0) return Outcome::fail(Err::BadArgs, "not an object");
  const int op = r.find(root, "op");
  if (op < 0) return Outcome::fail(Err::BadArgs, "op");
  if (!r.string_equals(op, "scan")) return Outcome::fail(Err::BadArgs, "op");
  return Outcome::done();
}

/** Writer that fills one `wifi_scan` NOTIFY frame with as many Networks as fit, and
 *  tells you how many it took from your list. `frame_idx` starts at 0 and goes up with
 *  each call; set `last` to `true` on the terminal frame (even if the list became empty).
 *
 *  Typical use:
 *    std::size_t i = 0, idx = 0;
 *    while (i < total) {
 *      std::size_t taken = 0;
 *      const auto n = core::ble::write_scan_frame(buf, cap, idx, false, nets + i, total - i, taken);
 *      // send buf[0..n] as a NOTIFY
 *      i += taken;
 *      ++idx;
 *    }
 *    const auto n = core::ble::write_scan_frame(buf, cap, idx, true, nullptr, 0, taken);  // last
 */
inline std::size_t write_scan_frame(char* buf,
                                    std::size_t cap,
                                    unsigned frame_idx,
                                    bool last,
                                    const Network* nets,
                                    std::size_t count,
                                    std::size_t& taken) noexcept {
  taken = 0;
  if (buf == nullptr || cap == 0) return 0;

  // Build once with all networks we are willing to include (starting with all of them);
  // if the result does not finish cleanly, try again with one fewer. The writer has no
  // "did an error happen" accessor exposed — `ok()` means "complete, no error" — so we
  // detect overflow by `ok()` after closing the brackets. Scan lists are short (tens),
  // so the retry loop is fine.
  auto build = [&](std::size_t n_included) -> std::size_t {
    JsonWriter w(buf, cap);
    w.begin_object()
        .kv("frame", static_cast<std::int64_t>(frame_idx))
        .kv("last", last)
        .key("nets")
        .begin_array();
    for (std::size_t i = 0; i < n_included; ++i) {
      const Network& n = nets[i];
      w.begin_object()
          .kv("ssid", n.ssid != nullptr ? n.ssid : "")
          .kv("rssi", static_cast<std::int64_t>(n.rssi))
          .kv("sec", n.sec != nullptr ? n.sec : "")
          .end_object();
    }
    w.end_array().end_object();
    return w.ok() ? w.size() : 0;
  };

  // Try all, then shrink on overflow. Caller gets `taken = n_included` of the chosen fit.
  // A frame with `taken == 0` when `count > 0` would be an empty-array envelope that still
  // succeeded — but it tells the caller "nothing was consumed", which, with the documented
  // consume-what-fit loop (`i += taken`), would be an infinite loop. In that case we refuse:
  // return 0 so the caller stops and either grows the buffer or skips the entry. A terminal
  // frame (no networks left, `count == 0`) legitimately reports `taken == 0, n > 0`.
  for (std::size_t n_try = count + 1; n_try-- > 0;) {
    if (count > 0 && n_try == 0) break;  // would mislead the caller — see note above
    const std::size_t n = build(n_try);
    if (n > 0) {
      taken = n_try;
      return n;
    }
  }
  return 0;
}

/** The parsed `apply` request. */
struct ApplyRequest {
  char ssid[kMaxSsidLen + 1] = {};
  char password[kMaxPasswordLen + 1] = {};
  char token[kMaxToken + 1] = {};
  bool keep_wifi = false;
  // The phone's own channel key, if it brought one. Optional so that an app
  // that predates the sealed channel can still set a hub up; it simply gets
  // no sealed channel until it learns how.
  bool has_key = false;
  std::uint8_t key[32] = {};
};

/** Parse a `{"ssid","password","token"}` frame — or `{"keep_wifi":true,"token"}` when
 *  re-pairing a phone to a hub that is already on Wi-Fi without changing credentials. */
template <typename Reader>
Outcome parse_apply_request(const Reader& r, ApplyRequest& out) noexcept {
  out = ApplyRequest{};
  const int root = r.root();
  if (root < 0) return Outcome::fail(Err::BadArgs, "not an object");
  bool keep = false;
  const int kw = r.find(root, "keep_wifi");
  if (kw >= 0 && r.get_bool(kw, keep) && keep) {
    out.keep_wifi = true;
  } else {
    if (!r.get_string(r.find(root, "ssid"), out.ssid, sizeof(out.ssid))) {
      return Outcome::fail(Err::BadArgs, "ssid");
    }
    if (!r.get_string(r.find(root, "password"), out.password, sizeof(out.password))) {
      return Outcome::fail(Err::BadArgs, "password");
    }
    const char* why = nullptr;
    if (!core::wifi_credentials_valid(out.ssid, out.password, &why)) {
      return Outcome::fail(Err::BadArgs, why != nullptr ? why : "credentials");
    }
  }
  if (!r.get_string(r.find(root, "token"), out.token, sizeof(out.token)) ||
      !token_valid(out.token)) {
    return Outcome::fail(Err::BadArgs, "token: 8..64 printable characters");
  }
  const int key = r.find(root, "key");
  if (key >= 0) {
    // Present but wrong is an error, never something to pass over: passing
    // over it would set the hub up and leave the phone locked out with no
    // sign of why.
    char hex[80] = {};
    if (!r.get_string(key, hex, sizeof(hex)) || !parse_hex_key(hex, out.key)) {
      return Outcome::fail(Err::BadArgs, "key: 64 hex characters");
    }
    out.has_key = true;
  }
  return Outcome::done();
}

/** Status pushed on the `apply` characteristic as the hub tries the credentials. */
enum class ApplyStage : std::uint8_t { Joining, Ok, Failed };

/** Build the status frame sent after `apply`. `ip`/`name`/`token` only used when `Ok`;
 *  `error` only when `Failed`. Returns bytes written or 0 on overflow. */
inline std::size_t write_apply_status(char* buf,
                                      std::size_t cap,
                                      ApplyStage stage,
                                      const char* ip_or_null,
                                      const char* name_or_null,
                                      const char* error_or_null,
                                      const char* token_or_null = nullptr) noexcept {
  JsonWriter w(buf, cap);
  w.begin_object();
  switch (stage) {
    case ApplyStage::Joining:
      w.kv("state", "joining");
      break;
    case ApplyStage::Ok:
      w.kv("state", "ok");
      if (ip_or_null != nullptr && ip_or_null[0] != '\0') w.kv("ip", ip_or_null);
      if (name_or_null != nullptr && name_or_null[0] != '\0') w.kv("name", name_or_null);
      if (token_or_null != nullptr && token_or_null[0] != '\0') w.kv("token", token_or_null);
      break;
    case ApplyStage::Failed:
      w.kv("state", "failed").kv("error", error_or_null != nullptr ? error_or_null : "unknown");
      break;
  }
  w.end_object();
  return w.ok() ? w.size() : 0;
}

/** Does this write look like a well-formed `abort`? Rule: either empty, or an object
 *  with `{"op":"abort"}`. Anything else is ignored. */
template <typename Reader>
bool is_abort_request(const Reader& r) noexcept {
  const int root = r.root();
  if (root < 0) return false;
  const int op = r.find(root, "op");
  return op >= 0 && r.string_equals(op, "abort");
}

/** Empty bodies — on BLE a 0-length write is normal — count as abort too. */
inline bool is_empty_abort(const char* body, std::size_t len) noexcept {
  if (body == nullptr || len == 0) return true;
  // One whitespace byte (a lot of BLE stacks send a single NUL) also counts.
  if (len == 1 && (body[0] == '\0' || body[0] == ' ' || body[0] == '\n')) return true;
  return false;
}

}  // namespace core::app::ble
