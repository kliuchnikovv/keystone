#include <doctest/doctest.h>

#include <array>
#include <cstdint>

#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"

using namespace hubproto;

// The chip-meta command is how the hub asks a co-processor to do something
// *about a device*: open the network, drop a device, make a device blink.
// It travels as a COMMAND whose entity id is the chip itself, and the body
// starts with two zero bytes (the body's own entity id) — that is what tells
// it apart from a command for a real entity.

TEST_CASE("a chip-meta command round-trips") {
  std::array<std::uint8_t, 8> buf{};
  for (const std::uint8_t attr : {kChipMetaPair, kChipMetaUnpair, kChipMetaIdentify}) {
    for (const std::uint16_t arg : {std::uint16_t{0}, std::uint16_t{1}, std::uint16_t{180},
                                     std::uint16_t{0x0100}, std::uint16_t{0xFFFF}}) {
      const EncodeResult r = encode_chip_meta(attr, arg, buf.data(), buf.size());
      REQUIRE(r.ok);
      CHECK(r.len == kChipMetaPayloadSize);
      // The body's entity id is zero — the chip itself is the subject.
      CHECK(buf[0] == 0);
      CHECK(buf[1] == 0);
      CHECK(buf[2] == attr);
      // Little-endian, like everything else on this link.
      CHECK(buf[3] == static_cast<std::uint8_t>(arg & 0xFF));
      CHECK(buf[4] == static_cast<std::uint8_t>((arg >> 8) & 0xFF));

      std::uint8_t back_attr = 0;
      std::uint16_t back_arg = 0;
      REQUIRE(decode_chip_meta(buf.data(), r.len, back_attr, back_arg));
      CHECK(back_attr == attr);
      CHECK(back_arg == arg);
    }
  }
}

TEST_CASE("a chip-meta command is told apart from a command for a real entity") {
  std::array<std::uint8_t, 8> buf{};
  REQUIRE(encode_chip_meta(kChipMetaUnpair, 0x0100, buf.data(), buf.size()).ok);
  // The chip-meta shape: entity id 0 and a body whose entity id is zero.
  CHECK(is_chip_meta(kSelfEntityId, buf.data(), kChipMetaPayloadSize));

  // A command for a real entity: the header carries the entity and the body
  // starts with the same id (encode_command's layout).
  std::array<std::uint8_t, 8> cmd{};
  cmd[0] = 0x00;
  cmd[1] = 0x01;  // entity 0x0100
  cmd[2] = 0x01;  // attr on_off
  CHECK_FALSE(is_chip_meta(0x0100, cmd.data(), cmd.size()));
  // Even with entity id 0 in the header, a body with a non-zero entity id is
  // not a chip-meta command.
  CHECK_FALSE(is_chip_meta(kSelfEntityId, cmd.data(), cmd.size()));
}

TEST_CASE("a chip-meta command refuses what it cannot carry") {
  std::array<std::uint8_t, 8> buf{};
  CHECK_FALSE(encode_chip_meta(kChipMetaUnpair, 0, buf.data(), kChipMetaPayloadSize - 1).ok);
  CHECK_FALSE(encode_chip_meta(kChipMetaUnpair, 0, nullptr, buf.size()).ok);

  std::uint8_t attr = 0;
  std::uint16_t arg = 0;
  CHECK_FALSE(decode_chip_meta(nullptr, kChipMetaPayloadSize, attr, arg));
  // Too short to hold the op and the argument.
  CHECK_FALSE(decode_chip_meta(buf.data(), 0, attr, arg));
  CHECK_FALSE(decode_chip_meta(buf.data(), 3, attr, arg));
  CHECK_FALSE(decode_chip_meta(buf.data(), 4, attr, arg));
}
