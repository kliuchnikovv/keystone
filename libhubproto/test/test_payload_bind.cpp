// BIND (0x68): tell the coordinator to bind a remote straight to a device.
#include "doctest/doctest.h"
#include <cstdint>

#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"

using namespace hubproto;

TEST_CASE("a bind request round-trips") {
  std::uint8_t buf[8] = {};
  const auto enc = encode_bind(BindOp::Bind, 0x0101, buf, sizeof(buf));
  REQUIRE(enc.ok);
  CHECK(enc.len == kBindSize);
  CHECK(buf[0] == 0);
  CHECK(buf[1] == 0x01);  // little endian
  CHECK(buf[2] == 0x01);

  BindOp op = BindOp::Unbind;
  std::uint16_t target = 0;
  REQUIRE(decode_bind(buf, enc.len, op, target));
  CHECK(op == BindOp::Bind);
  CHECK(target == 0x0101);
}

TEST_CASE("an unbind request round-trips") {
  std::uint8_t buf[8] = {};
  const auto enc = encode_bind(BindOp::Unbind, 0xBEEF, buf, sizeof(buf));
  REQUIRE(enc.ok);
  BindOp op = BindOp::Bind;
  std::uint16_t target = 0;
  REQUIRE(decode_bind(buf, enc.len, op, target));
  CHECK(op == BindOp::Unbind);
  CHECK(target == 0xBEEF);
}

TEST_CASE("a short buffer is refused by the decoder") {
  std::uint8_t buf[8] = {};
  REQUIRE(encode_bind(BindOp::Bind, 0x0101, buf, sizeof(buf)).ok);
  BindOp op{};
  std::uint16_t target = 0;
  CHECK_FALSE(decode_bind(buf, kBindSize - 1, op, target));
  CHECK_FALSE(decode_bind(buf, kBindSize + 1, op, target));  // a longer payload is not this message
  CHECK_FALSE(decode_bind(nullptr, kBindSize, op, target));
}

TEST_CASE("a small output buffer is refused by the encoder") {
  std::uint8_t buf[2] = {};
  CHECK_FALSE(encode_bind(BindOp::Bind, 0x0101, buf, sizeof(buf)).ok);
  CHECK_FALSE(encode_bind(BindOp::Bind, 0x0101, nullptr, kBindSize).ok);
}

TEST_CASE("an unknown op byte is refused") {
  const std::uint8_t raw[kBindSize] = {7, 0x01, 0x01};
  BindOp op{};
  std::uint16_t target = 0;
  CHECK_FALSE(decode_bind(raw, sizeof(raw), op, target));
}

TEST_CASE("binding to nothing is refused") {
  // Entity 0 is no device; unbinding is BindOp::Unbind, not a bind to zero.
  std::uint8_t buf[8] = {};
  CHECK_FALSE(encode_bind(BindOp::Bind, 0, buf, sizeof(buf)).ok);
  const std::uint8_t raw[kBindSize] = {0, 0, 0};
  BindOp op{};
  std::uint16_t target = 0;
  CHECK_FALSE(decode_bind(raw, sizeof(raw), op, target));
}

TEST_CASE("Bind is a known message type") {
  CHECK(is_known_type(static_cast<std::uint8_t>(MsgType::Bind)));
  CHECK(static_cast<std::uint8_t>(MsgType::Bind) == 0x68);
}
