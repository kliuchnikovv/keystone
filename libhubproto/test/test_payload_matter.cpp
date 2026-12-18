#include <doctest/doctest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

#include "hubproto/frame.hpp"
#include "hubproto/message.hpp"
#include "hubproto/payload.hpp"

using namespace hubproto;

TEST_CASE("Matter message types are known and sit at the documented codes") {
  CHECK(static_cast<std::uint8_t>(MsgType::MatterPair) == 0x60);
  CHECK(static_cast<std::uint8_t>(MsgType::MatterResult) == 0x61);
  CHECK(is_known_type(0x60));
  CHECK(is_known_type(0x61));
  CHECK_FALSE(is_known_type(0x6F));
}

TEST_CASE("MATTER_PAIR carries the kind and the bytes, and round-trips") {
  const std::array<std::uint8_t, 12> onboarding = {
      0x00, 0x01, 0xf1, 0xff, 0x00, 0x80, 0x00, 0x0f, 0xa1, 0xb2, 0xc3, 0xd4};
  std::array<std::uint8_t, 80> buf{};
  auto r = encode_matter_pair(kMatterKindManufacturer, onboarding.data(), onboarding.size(),
                               buf.data(), buf.size());
  REQUIRE(r.ok);
  CHECK(r.len == kMatterPairHeader + onboarding.size());
  CHECK(buf[0] == kMatterKindManufacturer);
  CHECK(buf[1] == onboarding.size());

  MatterPairView view{};
  REQUIRE(decode_matter_pair(buf.data(), r.len, view));
  CHECK(view.kind == kMatterKindManufacturer);
  CHECK(view.len == onboarding.size());
  for (std::size_t i = 0; i < onboarding.size(); ++i) CHECK(view.bytes[i] == onboarding[i]);
}

TEST_CASE("MATTER_PAIR refuses what it cannot carry") {
  std::array<std::uint8_t, 80> buf{};
  const std::uint8_t one = 0x42;
  // No bytes at all: there is nothing to introduce.
  CHECK_FALSE(encode_matter_pair(kMatterKindQr, &one, 0, buf.data(), buf.size()).ok);
  // More than a frame can hold.
  std::array<std::uint8_t, kMatterMaxPayload + 1> big{};
  CHECK_FALSE(encode_matter_pair(kMatterKindQr, big.data(), big.size(), buf.data(), buf.size()).ok);
  // The room in the buffer.
  CHECK_FALSE(encode_matter_pair(kMatterKindQr, &one, 1, buf.data(), 2).ok);

  // A length that does not match the bytes.
  buf[0] = kMatterKindQr;
  buf[1] = 4;
  MatterPairView view{};
  CHECK_FALSE(decode_matter_pair(buf.data(), 5, view));  // too short
  CHECK_FALSE(decode_matter_pair(buf.data(), 7, view));  // too long
  buf[1] = 0;
  CHECK_FALSE(decode_matter_pair(buf.data(), 6, view));  // an empty payload
  // A kind nobody knows how to parse.
  buf[0] = kMatterKindQr + 1;
  buf[1] = 4;
  CHECK_FALSE(decode_matter_pair(buf.data(), 6, view));
}

TEST_CASE("MATTER_RESULT has the exact little-endian layout and round-trips") {
  MatterResult in{};
  in.state = MatterState::Done;
  in.code = MatterCode::Ok;
  in.entity_id = 0x0301;

  std::array<std::uint8_t, 8> buf{};
  auto r = encode_matter_result(in, buf.data(), buf.size());
  REQUIRE(r.ok);
  CHECK(r.len == 4);
  CHECK(buf[0] == static_cast<std::uint8_t>(MatterState::Done));
  CHECK(buf[1] == static_cast<std::uint8_t>(MatterCode::Ok));
  CHECK(buf[2] == 0x01);
  CHECK(buf[3] == 0x03);

  MatterResult out{};
  REQUIRE(decode_matter_result(buf.data(), r.len, out));
  CHECK(out.state == MatterState::Done);
  CHECK(out.code == MatterCode::Ok);
  CHECK(out.entity_id == 0x0301);
  CHECK_FALSE(decode_matter_result(buf.data(), 3, out));
  CHECK_FALSE(decode_matter_result(buf.data(), 5, out));
  CHECK_FALSE(encode_matter_result(in, buf.data(), 3).ok);

  // A state or a code we do not know is not ours to interpret.
  buf[0] = 99;
  CHECK_FALSE(decode_matter_result(buf.data(), 4, out));
  buf[0] = static_cast<std::uint8_t>(MatterState::Done);
  buf[1] = 99;
  CHECK_FALSE(decode_matter_result(buf.data(), 4, out));
}

TEST_CASE("the Matter payload fits one frame") {
  CHECK(kMatterPairHeader + kMatterMaxPayload <= kMaxPayloadSize);
}

// ---- MatterShare / MatterShareCode ------------------------------------------------

TEST_CASE("MATTER_SHARE carries the duration and the request id, and round-trips") {
  std::array<std::uint8_t, 16> buf{};
  auto r = encode_matter_share(300, 0xDEADBEEF, buf.data(), buf.size());
  REQUIRE(r.ok);
  CHECK(r.len == kMatterSharePayloadSize);
  // The bytes are spelled out here rather than masked inline: doctest refuses
  // an expression with a bitwise '&' in it ("Expression Too Complex").
  constexpr std::uint8_t kSecondsLo = 300 & 0xFF;
  constexpr std::uint8_t kSecondsHi = (300 >> 8) & 0xFF;
  CHECK(buf[0] == kSecondsLo);
  CHECK(buf[1] == kSecondsHi);
  CHECK(buf[2] == 0xEF);  // req_id u32 LE
  CHECK(buf[5] == 0xDE);

  std::uint16_t seconds = 0;
  std::uint32_t req_id = 0;
  REQUIRE(decode_matter_share(buf.data(), r.len, seconds, req_id));
  CHECK(seconds == 300);
  CHECK(req_id == 0xDEADBEEF);

  // A duration outside 1..900 is refused on both sides.
  CHECK_FALSE(encode_matter_share(0, 1, buf.data(), buf.size()).ok);
  CHECK_FALSE(encode_matter_share(901, 1, buf.data(), buf.size()).ok);
  CHECK_FALSE(encode_matter_share(300, 1, buf.data(), 4).ok);  // no room
}

TEST_CASE("MATTER_SHARE_CODE carries the code and the QR payload, and round-trips") {
  const char* code = "3497-0112-332";
  const char* qr = "MT:Y.K9042C00KA0648G00";
  std::array<std::uint8_t, 128> buf{};
  auto r = encode_matter_share_code(280, 0xDEADBEEF, code, qr, buf.data(), buf.size());
  REQUIRE(r.ok);
  CHECK(r.len == 2 + 4 + 1 + std::strlen(code) + 2 + std::strlen(qr));

  MatterShareCodeView view{};
  REQUIRE(decode_matter_share_code(buf.data(), r.len, view));
  CHECK(view.expires_in == 280);
  // The request id travels back, so the brain can tell which request this is.
  CHECK(view.req_id == 0xDEADBEEF);
  CHECK(view.code_len == std::strlen(code));
  CHECK(std::string(view.code, view.code_len) == code);
  CHECK(view.qr_len == std::strlen(qr));
  CHECK(std::string(view.qr, view.qr_len) == qr);
}

TEST_CASE("MATTER_SHARE_CODE works without a QR payload") {
  const char* code = "3497-0112-332";
  std::array<std::uint8_t, 64> buf{};
  auto r = encode_matter_share_code(60, 7, code, nullptr, buf.data(), buf.size());
  REQUIRE(r.ok);

  MatterShareCodeView view{};
  REQUIRE(decode_matter_share_code(buf.data(), r.len, view));
  CHECK(view.req_id == 7);
  CHECK(view.code_len == std::strlen(code));
  CHECK(view.qr_len == 0);
}

TEST_CASE("MATTER_SHARE_CODE refuses what it cannot carry") {
  std::array<std::uint8_t, 64> buf{};
  // No code at all: there is nothing to type.
  CHECK_FALSE(encode_matter_share_code(60, 1, "", nullptr, buf.data(), buf.size()).ok);
  CHECK_FALSE(encode_matter_share_code(60, 1, nullptr, nullptr, buf.data(), buf.size()).ok);
  // A code longer than the manual code can be.
  const std::string long_code(kMatterShareCodeMaxLen + 1, '1');
  CHECK_FALSE(encode_matter_share_code(60, 1, long_code.c_str(), nullptr, buf.data(), buf.size()).ok);
  // No room in the buffer.
  CHECK_FALSE(encode_matter_share_code(60, 1, "3497-0112-332", nullptr, buf.data(), 8).ok);
}

TEST_CASE("MATTER_SHARE_CODE refuses a frame that does not add up") {
  const char* code = "3497-0112-332";
  const char* qr = "MT:Y.K9042C00KA0648G00";
  std::array<std::uint8_t, 128> buf{};
  auto r = encode_matter_share_code(280, 1, code, qr, buf.data(), buf.size());
  REQUIRE(r.ok);

  MatterShareCodeView view{};
  CHECK_FALSE(decode_matter_share_code(buf.data(), 5, view));    // too short
  CHECK_FALSE(decode_matter_share_code(buf.data(), r.len - 1, view));  // a byte missing
  CHECK_FALSE(decode_matter_share_code(buf.data(), r.len + 1, view));  // a byte too many
  // A code length of zero is not a code.
  buf[6] = 0;
  CHECK_FALSE(decode_matter_share_code(buf.data(), r.len, view));
}
