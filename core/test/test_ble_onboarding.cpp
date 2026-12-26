#include <doctest/doctest.h>

#include <cstring>
#include <string>

#include "core/ble_onboarding.hpp"
#include "core/json.hpp"

using namespace core::app::ble;
using core::BasicJsonReader;

namespace {

// A reader big enough for anything we throw at it here.
using Reader = BasicJsonReader<64>;

bool parse_into(Reader& r, const char* s) {
  return r.parse(s, std::strlen(s));
}

}  // namespace

TEST_CASE("HubInfo serialises into one compact JSON object") {
  char buf[256];
  HubInfo info;
  info.model = "keystone";
  info.fw = "2026.12";
  info.mac = "AA:BB:CC:DD:EE:FF";
  info.name = "Keystone-EEFF";
  info.fp = "aa:bb:cc:dd";
  const std::size_t n = write_info(info, buf, sizeof(buf));
  REQUIRE(n > 0);

  Reader r;
  REQUIRE(parse_into(r, buf));
  const int root = r.root();
  CHECK(r.string_equals(r.find(root, "model"), "keystone"));
  CHECK(r.string_equals(r.find(root, "fw"), "2026.12"));
  CHECK(r.string_equals(r.find(root, "name"), "Keystone-EEFF"));
  CHECK(r.string_equals(r.find(root, "fp"), "aa:bb:cc:dd"));
}

TEST_CASE("HubInfo accepts missing optional fields as empty strings") {
  char buf[128];
  HubInfo info;
  info.fw = "";
  info.mac = "";
  info.name = "";
  info.fp = "";  // no TLS identity
  const std::size_t n = write_info(info, buf, sizeof(buf));
  REQUIRE(n > 0);

  Reader r;
  REQUIRE(parse_into(r, buf));
  CHECK(r.string_equals(r.find(r.root(), "fp"), ""));
}

TEST_CASE("HubInfo returns 0 when the buffer cannot hold the object") {
  char buf[8];
  HubInfo info;
  info.fw = "a-lot-of-characters-here";
  info.mac = "AA:BB:CC:DD:EE:FF";
  CHECK(write_info(info, buf, sizeof(buf)) == 0);
}

TEST_CASE("parse_scan_request accepts {op:scan} and nothing else") {
  Reader r;
  REQUIRE(parse_into(r, R"({"op":"scan"})"));
  CHECK(parse_scan_request(r).ok);

  REQUIRE(parse_into(r, R"({"op":"scan","extra":42})"));  // forward-compat
  CHECK(parse_scan_request(r).ok);

  REQUIRE(parse_into(r, R"({"op":"apply"})"));
  CHECK_FALSE(parse_scan_request(r).ok);

  REQUIRE(parse_into(r, R"({})"));
  CHECK_FALSE(parse_scan_request(r).ok);
}

TEST_CASE("one scan frame fits several networks and marks itself last") {
  Network nets[3] = {
      {"home", -42, "wpa2"},
      {"guest", -68, "wpa2"},
      {"iot-5g", -73, "wpa3"},
  };
  char buf[kFrameBudget];
  std::size_t taken = 0;
  const std::size_t n = write_scan_frame(buf, sizeof(buf), 0, true, nets, 3, taken);
  REQUIRE(n > 0);
  CHECK(taken == 3);

  Reader r;
  REQUIRE(r.parse(buf, n));
  const int root = r.root();
  std::int64_t idx = -1;
  REQUIRE(r.get_i64(r.find(root, "frame"), idx));
  CHECK(idx == 0);
  bool last = false;
  REQUIRE(r.get_bool(r.find(root, "last"), last));
  CHECK(last);
  const int arr = r.find(root, "nets");
  REQUIRE(arr >= 0);
  CHECK(r.count(arr) == 3);

  const int first = r.at(arr, 0);
  CHECK(r.string_equals(r.find(first, "ssid"), "home"));
  std::int64_t rssi = 0;
  REQUIRE(r.get_i64(r.find(first, "rssi"), rssi));
  CHECK(rssi == -42);
  CHECK(r.string_equals(r.find(first, "sec"), "wpa2"));
}

TEST_CASE("a terminal frame with no networks is still valid") {
  char buf[kFrameBudget];
  std::size_t taken = 999;
  const std::size_t n = write_scan_frame(buf, sizeof(buf), 4, true, nullptr, 0, taken);
  REQUIRE(n > 0);
  CHECK(taken == 0);

  Reader r;
  REQUIRE(r.parse(buf, n));
  CHECK(r.count(r.find(r.root(), "nets")) == 0);
  bool last = false;
  REQUIRE(r.get_bool(r.find(r.root(), "last"), last));
  CHECK(last);
}

TEST_CASE("a scan frame rebuilds cleanly when the next network would overflow") {
  // Pack enough networks that not all of them can fit a tight buffer. Each entry is
  // about 48 bytes of JSON, so a 180-byte buffer holds ~3 of them plus the envelope.
  Network nets[8];
  const char* names[8] = {"a1", "a2", "a3", "a4", "a5", "a6", "a7", "a8"};
  for (int i = 0; i < 8; ++i) {
    nets[i] = {names[i], -40 - i, "wpa2"};
  }
  char buf[180];
  std::size_t taken = 0;
  const std::size_t n = write_scan_frame(buf, sizeof(buf), 0, false, nets, 8, taken);
  REQUIRE(n > 0);
  CHECK(taken > 0);
  CHECK(taken < 8);

  Reader r;
  REQUIRE(r.parse(buf, n));
  CHECK(static_cast<std::size_t>(r.count(r.find(r.root(), "nets"))) == taken);
}

TEST_CASE("a scan frame returns 0 when even the envelope does not fit") {
  char buf[16];
  std::size_t taken = 999;
  CHECK(write_scan_frame(buf, sizeof(buf), 0, true, nullptr, 0, taken) == 0);
}

TEST_CASE("a scan frame refuses to make zero progress when the caller asked for networks") {
  // Buffer fits the envelope but not one network. We must NOT return taken==0, n>0: the
  // documented consume-loop (`i += taken`) would spin forever on that answer.
  Network nets[2] = {
      {"somewhat-long-ssid-name", -60, "wpa2"},
      {"another", -70, "wpa2"},
  };
  // Tight buffer: ~60 bytes holds the envelope with an empty array, but no network entry.
  char buf[64];
  std::size_t taken = 999;
  const std::size_t n = write_scan_frame(buf, sizeof(buf), 0, false, nets, 2, taken);
  CHECK(n == 0);
  CHECK(taken == 0);
}

TEST_CASE("apply request requires valid ssid, password and token") {
  Reader r;
  ApplyRequest req;

  REQUIRE(parse_into(r, R"({"ssid":"Home","password":"secret12","token":"abcdefgh"})"));
  const auto good = parse_apply_request(r, req);
  CHECK(good.ok);
  CHECK(std::string(req.ssid) == "Home");
  CHECK(std::string(req.password) == "secret12");
  CHECK(std::string(req.token) == "abcdefgh");

  // Missing token.
  REQUIRE(parse_into(r, R"({"ssid":"Home","password":"secret12"})"));
  CHECK_FALSE(parse_apply_request(r, req).ok);

  // Too-short password.
  REQUIRE(parse_into(r, R"({"ssid":"Home","password":"short","token":"abcdefgh"})"));
  CHECK_FALSE(parse_apply_request(r, req).ok);

  // Open network (empty password) is allowed by wifi_credentials_valid.
  REQUIRE(parse_into(r, R"({"ssid":"Home","password":"","token":"abcdefgh"})"));
  CHECK(parse_apply_request(r, req).ok);

  // Token with a space is refused.
  REQUIRE(parse_into(r, R"({"ssid":"Home","password":"secret12","token":"with space"})"));
  CHECK_FALSE(parse_apply_request(r, req).ok);

  // Token too short.
  REQUIRE(parse_into(r, R"({"ssid":"Home","password":"secret12","token":"short"})"));
  CHECK_FALSE(parse_apply_request(r, req).ok);
}

TEST_CASE("apply status frames carry the right fields per stage") {
  char buf[200];
  std::size_t n = write_apply_status(buf, sizeof(buf), ApplyStage::Joining, nullptr, nullptr, nullptr);
  REQUIRE(n > 0);
  Reader r;
  REQUIRE(r.parse(buf, n));
  CHECK(r.string_equals(r.find(r.root(), "state"), "joining"));
  CHECK(r.find(r.root(), "ip") < 0);
  CHECK(r.find(r.root(), "error") < 0);

  n = write_apply_status(buf, sizeof(buf), ApplyStage::Ok, "192.168.1.42", "keystone-eeff", nullptr);
  REQUIRE(n > 0);
  REQUIRE(r.parse(buf, n));
  CHECK(r.string_equals(r.find(r.root(), "state"), "ok"));
  CHECK(r.string_equals(r.find(r.root(), "ip"), "192.168.1.42"));
  CHECK(r.string_equals(r.find(r.root(), "name"), "keystone-eeff"));

  n = write_apply_status(buf, sizeof(buf), ApplyStage::Failed, nullptr, nullptr, "bad_password");
  REQUIRE(n > 0);
  REQUIRE(r.parse(buf, n));
  CHECK(r.string_equals(r.find(r.root(), "state"), "failed"));
  CHECK(r.string_equals(r.find(r.root(), "error"), "bad_password"));
}

TEST_CASE("apply status omits ip/name on Ok when not provided") {
  char buf[128];
  const std::size_t n = write_apply_status(buf, sizeof(buf), ApplyStage::Ok, nullptr, nullptr, nullptr);
  REQUIRE(n > 0);
  Reader r;
  REQUIRE(r.parse(buf, n));
  CHECK(r.string_equals(r.find(r.root(), "state"), "ok"));
  CHECK(r.find(r.root(), "ip") < 0);
  CHECK(r.find(r.root(), "name") < 0);
}

TEST_CASE("abort recognises both explicit {op:abort} and empty bodies") {
  Reader r;
  REQUIRE(parse_into(r, R"({"op":"abort"})"));
  CHECK(is_abort_request(r));

  REQUIRE(parse_into(r, R"({"op":"scan"})"));
  CHECK_FALSE(is_abort_request(r));

  CHECK(is_empty_abort(nullptr, 0));
  CHECK(is_empty_abort("", 0));
  CHECK(is_empty_abort("\0", 1));
  CHECK_FALSE(is_empty_abort("x", 1));
}

TEST_CASE("HubInfo includes current Wi-Fi ssid only when non-empty") {
  char buf[256];
  HubInfo info;
  info.name = "Keystone-48C0";
  info.ssid = "MyHomeWiFi";
  const std::size_t n = write_info(info, buf, sizeof(buf));
  REQUIRE(n > 0);
  Reader r;
  REQUIRE(r.parse(buf, n));
  CHECK(r.string_equals(r.find(r.root(), "ssid"), "MyHomeWiFi"));
}

TEST_CASE("apply request with keep_wifi skips Wi-Fi credentials and still validates token") {
  Reader r;
  ApplyRequest req;

  REQUIRE(parse_into(r, R"({"keep_wifi":true,"token":"abcdefgh"})"));
  CHECK(parse_apply_request(r, req).ok);
  CHECK(req.keep_wifi);
  CHECK(std::string(req.token) == "abcdefgh");
  CHECK(std::string(req.ssid).empty());

  REQUIRE(parse_into(r, R"({"keep_wifi":true,"token":"short"})"));
  CHECK_FALSE(parse_apply_request(r, req).ok);
}

TEST_CASE("apply status Ok includes active token when provided") {
  char buf[256];
  const std::size_t n =
      write_apply_status(buf, sizeof(buf), ApplyStage::Ok, "192.168.0.33", "home", nullptr, "existing-token-123");
  REQUIRE(n > 0);
  Reader r;
  REQUIRE(r.parse(buf, n));
  CHECK(r.string_equals(r.find(r.root(), "state"), "ok"));
  CHECK(r.string_equals(r.find(r.root(), "ip"), "192.168.0.33"));
  CHECK(r.string_equals(r.find(r.root(), "token"), "existing-token-123"));
}

TEST_CASE("the info characteristic carries the hub's channel key") {
  char buf[512];
  HubInfo i;
  i.fw = "1.0";
  i.mac = "AA:BB:CC:DD:EE:FF";
  i.name = "Keystone-EEFF";
  // Over Bluetooth is one of the two places a phone first meets a hub, and in
  // IK it cannot start a handshake without this key.
  i.hub_key = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
  const std::size_t n = write_info(i, buf, sizeof(buf));
  REQUIRE(n > 0);
  const std::string s(buf, n);
  CHECK(s.find("\"hub_key\":\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\"") !=
        std::string::npos);

  HubInfo blank;
  blank.fw = "1.0";
  const std::size_t m = write_info(blank, buf, sizeof(buf));
  REQUIRE(m > 0);
  CHECK(std::string(buf, m).find("hub_key") == std::string::npos);
}

TEST_CASE("apply may carry the phone's own key, and still works without one") {
  const char* k64 = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
  {
    const std::string frame = std::string(R"({"ssid":"home","password":"secret12","token":"abcdefgh","key":")") +
                              k64 + R"("})";
    Reader r;
    REQUIRE(r.parse(frame.data(), frame.size()));
    ApplyRequest out;
    const Outcome o = parse_apply_request(r, out);
    REQUIRE(o.ok);
    CHECK(out.has_key);
    CHECK(out.key[0] == 0x00);
    CHECK(out.key[31] == 0x1f);
  }
  {
    // An app that predates all this still sets a hub up: it just gets no
    // sealed channel until it learns how.
    const std::string frame = R"({"ssid":"home","password":"secret12","token":"abcdefgh"})";
    Reader r;
    REQUIRE(r.parse(frame.data(), frame.size()));
    ApplyRequest out;
    const Outcome o = parse_apply_request(r, out);
    REQUIRE(o.ok);
    CHECK_FALSE(out.has_key);
  }
  {
    // A key that is there but wrong is an error, not something to ignore:
    // ignoring it would set the hub up and silently leave the phone out.
    const std::string frame = R"({"ssid":"home","password":"secret12","token":"abcdefgh","key":"nope"})";
    Reader r;
    REQUIRE(r.parse(frame.data(), frame.size()));
    ApplyRequest out;
    CHECK_FALSE(parse_apply_request(r, out).ok);
  }
}
