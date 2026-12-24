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

TEST_CASE("a binding to a group carries the group and its members") {
  std::uint8_t buf[kBindGroupMaxSize] = {};
  const std::uint16_t members[] = {0x0100, 0x0101, 0x0203};
  const auto enc = encode_bind_group(BindOp::Bind, 7, members, 3, buf, sizeof(buf));
  REQUIRE(enc.ok);
  CHECK(enc.len == kBindGroupHeader + 3 * 2);
  // The reserved target is what tells the two shapes apart on the wire.
  CHECK(bind_is_group(buf, enc.len));
  BindOp not_a_device{};
  std::uint16_t no_target = 0;
  CHECK_FALSE(decode_bind(buf, enc.len, not_a_device, no_target));

  BindOp op = BindOp::Unbind;
  std::uint8_t group = 0;
  std::uint16_t got[kBindGroupMaxMembers] = {};
  std::size_t count = 0;
  REQUIRE(decode_bind_group(buf, enc.len, op, group, got, count));
  CHECK(op == BindOp::Bind);
  CHECK(group == 7);
  REQUIRE(count == 3);
  CHECK(got[0] == 0x0100);
  CHECK(got[1] == 0x0101);
  CHECK(got[2] == 0x0203);
}

TEST_CASE("an unbind from a group round-trips, and a device binding is not one") {
  std::uint8_t buf[kBindGroupMaxSize] = {};
  const std::uint16_t members[] = {0x0100};
  const auto enc = encode_bind_group(BindOp::Unbind, 255, members, 1, buf, sizeof(buf));
  REQUIRE(enc.ok);
  BindOp op = BindOp::Bind;
  std::uint8_t group = 0;
  std::uint16_t got[kBindGroupMaxMembers] = {};
  std::size_t count = 0;
  REQUIRE(decode_bind_group(buf, enc.len, op, group, got, count));
  CHECK(op == BindOp::Unbind);
  CHECK(group == 255);
  CHECK(count == 1);

  std::uint8_t dev[8] = {};
  REQUIRE(encode_bind(BindOp::Bind, 0x0101, dev, sizeof(dev)).ok);
  CHECK_FALSE(bind_is_group(dev, kBindSize));
  CHECK_FALSE(decode_bind_group(dev, kBindSize, op, group, got, count));
}

TEST_CASE("a group binding that makes no sense is refused") {
  std::uint8_t buf[kBindGroupMaxSize] = {};
  const std::uint16_t members[] = {0x0100, 0x0101, 0, 0x0102, 0x0103,
                                   0x0104, 0x0105, 0x0106, 0x0107};
  CHECK_FALSE(encode_bind_group(BindOp::Bind, 0, members, 2, buf, sizeof(buf)).ok);    // no group
  CHECK_FALSE(encode_bind_group(BindOp::Bind, 1, members, 0, buf, sizeof(buf)).ok);    // nobody
  CHECK_FALSE(encode_bind_group(BindOp::Bind, 1, members, 9, buf, sizeof(buf)).ok);    // too many
  CHECK_FALSE(encode_bind_group(BindOp::Bind, 1, members, 3, buf, sizeof(buf)).ok);    // a 0 member
  CHECK_FALSE(encode_bind_group(BindOp::Bind, 1, members, 2, buf, kBindGroupHeader).ok);  // no room

  REQUIRE(encode_bind_group(BindOp::Bind, 1, members, 2, buf, sizeof(buf)).ok);
  BindOp op{};
  std::uint8_t group = 0;
  std::uint16_t got[kBindGroupMaxMembers] = {};
  std::size_t count = 0;
  const std::size_t len = kBindGroupHeader + 4;
  CHECK_FALSE(decode_bind_group(buf, len - 1, op, group, got, count));  // a member cut in half
  CHECK_FALSE(decode_bind_group(buf, len + 2, op, group, got, count));  // more than it says
  buf[4] = 0;                                                           // count 0
  CHECK_FALSE(decode_bind_group(buf, len, op, group, got, count));
}
