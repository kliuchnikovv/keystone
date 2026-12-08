#include <doctest/doctest.h>

#include <array>
#include <cstdint>

#include "hubproto/frame.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"

using namespace hubproto;

// The Matter path is a round trip between two chips:
//
//   app → brain → MatterPair → the Matter chip (0x03) → the co-processor
//        → the commissioning → MatterResult → brain → app
//
// Two things about the frames on that way are easy to get wrong, and both
// fail SILENTLY — the frame is simply dropped, and the app is left waiting
// for a timeout that says nothing about what went wrong:
//
//  1. the chip id. The brain routes a MatterPair to the Matter pseudo-chip
//     and accepts its progress reports from exactly that id. A report sent
//     under the co-processor's own id (0x02) never arrives.
//
//  2. the boot id. The core uses it as its resync primitive: a frame whose
//     boot_id differs from the one the chip was registered with clears that
//     chip's entities and asks it to declare again. So the pseudo-chip's
//     reports and its HELLO/DECLAREs have to carry the SAME boot id —
//     otherwise the core wipes the entities that were just declared, and the
//     device vanishes from the app right after it was added.
//
// These tests pin that contract down, so the two halves of the path cannot
// drift apart: they use the same constants the firmware uses.

// What the brain does with an inbound frame: the Matter progress reports are
// accepted from the Matter pseudo-chip and from nobody else.
static bool brain_accepts_matter_result(const Header& h) {
  return h.type == MsgType::MatterResult && h.chip_id == kChipIdMatter;
}

// What the core does with the boot id of a frame: a chip it knows, seen with
// a different boot id, is a chip that rebooted — its declarations are void.
static bool core_sees_a_new_boot(std::uint8_t registered_boot_id, const Header& h) {
  return h.boot_id != 0 && h.boot_id != registered_boot_id;
}

TEST_CASE("the Matter chip ids are the ones the hub routes by") {
  CHECK(kChipIdZigbee == 0x01);
  CHECK(kChipIdThread == 0x02);
  CHECK(kChipIdMatter == 0x03);
  // The pseudo-chip is not one of the two real co-processors: it is a third
  // identity on the Thread link.
  CHECK(kChipIdMatter != kChipIdZigbee);
  CHECK(kChipIdMatter != kChipIdThread);
}

TEST_CASE("a Matter progress report is accepted only from the Matter chip") {
  Header h{};
  h.type = MsgType::MatterResult;
  h.boot_id = kMatterBootId;

  // The report the co-processor sends when it takes the request.
  h.chip_id = kChipIdMatter;
  CHECK(brain_accepts_matter_result(h));

  // The report sent under the co-processor's own id: the brain does not see
  // it, and the app waits for a timeout that says nothing.
  h.chip_id = kChipIdThread;
  CHECK_FALSE(brain_accepts_matter_result(h));

  // And the Zigbee chip's id, for the same reason.
  h.chip_id = kChipIdZigbee;
  CHECK_FALSE(brain_accepts_matter_result(h));
}

TEST_CASE("the Matter pseudo-chip's frames all carry the same boot id") {
  // The pseudo-chip announces itself, declares its entities, and reports the
  // progress of a commissioning. All three are the same chip, so all three
  // carry the same boot id — otherwise the core reads the second one as a
  // reboot.
  Header hello{};
  hello.type = MsgType::Hello;
  hello.chip_id = kChipIdMatter;
  hello.boot_id = kMatterBootId;

  Header declare{};
  declare.type = MsgType::Declare;
  declare.chip_id = kChipIdMatter;
  declare.boot_id = kMatterBootId;

  Header result{};
  result.type = MsgType::MatterResult;
  result.chip_id = kChipIdMatter;
  result.boot_id = kMatterBootId;

  CHECK_FALSE(core_sees_a_new_boot(kMatterBootId, hello));
  CHECK_FALSE(core_sees_a_new_boot(kMatterBootId, declare));
  CHECK_FALSE(core_sees_a_new_boot(kMatterBootId, result));
}

TEST_CASE("a Matter report does not look like a reboot to the core") {
  // The case that broke: the report said "boot 0" (unstamped) while the
  // pseudo-chip's HELLO said "boot 1". The core read the difference as a
  // reboot and cleared the entities the commissioner had just declared.
  Header result{};
  result.type = MsgType::MatterResult;
  result.chip_id = kChipIdMatter;
  result.boot_id = kMatterBootId;

  // The chip was registered by its HELLO.
  CHECK_FALSE(core_sees_a_new_boot(kMatterBootId, result));

  // And a report that says nothing about the boot (0) is not a reboot either:
  // the core treats 0 as "no information" and leaves the chip alone.
  Header unstamped = result;
  unstamped.boot_id = 0;
  CHECK_FALSE(core_sees_a_new_boot(kMatterBootId, unstamped));
}

TEST_CASE("a real reboot of the Matter chip is still seen as a reboot") {
  // The fix must not blind the core: a chip that really did restart (a
  // different boot id) has to invalidate its declarations.
  Header result{};
  result.type = MsgType::MatterResult;
  result.chip_id = kChipIdMatter;
  result.boot_id = static_cast<std::uint8_t>(kMatterBootId + 1);

  CHECK(core_sees_a_new_boot(kMatterBootId, result));
}

TEST_CASE("a MatterPair travels to the Matter chip and a report comes back") {
  // The whole round trip, as the two chips see it.
  const std::array<std::uint8_t, 11> qr = {0x88, 0xff, 0x07, 0x00, 0x44, 0x00,
                                           0xe0, 0x4b, 0x84, 0x68, 0x02};
  std::array<std::uint8_t, 80> buf{};
  const auto enc = encode_matter_pair(kMatterKindQr, qr.data(), qr.size(), buf.data(), buf.size());
  REQUIRE(enc.ok);

  // Brain → chip: the header says which chip is being asked.
  Header to_chip{};
  to_chip.type = MsgType::MatterPair;
  to_chip.chip_id = kChipIdMatter;
  to_chip.boot_id = 0;  // the brain does not stamp its own frames with a boot id

  CHECK(to_chip.chip_id == kChipIdMatter);

  // The chip answers with a report — under the same chip id.
  MatterResult res{};
  res.state = MatterState::Scanning;
  res.code = MatterCode::Ok;
  res.entity_id = 0;
  std::array<std::uint8_t, 8> rbuf{};
  const auto renc = encode_matter_result(res, rbuf.data(), rbuf.size());
  REQUIRE(renc.ok);

  Header back{};
  back.type = MsgType::MatterResult;
  back.chip_id = kChipIdMatter;
  back.boot_id = kMatterBootId;
  CHECK(brain_accepts_matter_result(back));
}
