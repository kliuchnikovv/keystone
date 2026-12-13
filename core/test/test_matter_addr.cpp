#include <doctest/doctest.h>

#include <cstring>
#include <vector>

#include "core/matter_addr.hpp"

using namespace core::matter;

namespace {

// A sample IPv6 operational address — Thread OMR prefix + interface id.
// This is what the commissioner reads from the active CASE session and the
// server image reads back from NVS to open a new session without DNS-SD.
const std::uint8_t kSampleIpv6[kIpv6Len] = {
    0xfd, 0x88, 0x4c, 0x5d, 0xa9, 0x3a, 0x00, 0x01,
    0xec, 0xa8, 0x6f, 0x5d, 0xc7, 0x52, 0x4b, 0x17,
};

}  // namespace

TEST_CASE("an empty address table round-trips as an empty table") {
  SavedAddrs addrs;
  std::uint8_t buf[kSavedAddrsSize];
  CHECK(encode_saved_addrs(addrs, buf, sizeof(buf)));

  SavedAddrs decoded;
  CHECK(decode_saved_addrs(buf, sizeof(buf), decoded));
  for (const auto& slot : decoded.slots) {
    CHECK(slot.used == false);
    CHECK(slot.port == 0);
  }
}

TEST_CASE("one saved address round-trips byte-for-byte") {
  SavedAddrs addrs;
  addrs.slots[1].used = true;
  addrs.slots[1].port = 5540;
  std::memcpy(addrs.slots[1].ipv6, kSampleIpv6, kIpv6Len);

  std::uint8_t buf[kSavedAddrsSize];
  CHECK(encode_saved_addrs(addrs, buf, sizeof(buf)));

  SavedAddrs decoded;
  CHECK(decode_saved_addrs(buf, sizeof(buf), decoded));
  CHECK(decoded.slots[0].used == false);
  CHECK(decoded.slots[1].used == true);
  CHECK(decoded.slots[1].port == 5540);
  CHECK(std::memcmp(decoded.slots[1].ipv6, kSampleIpv6, kIpv6Len) == 0);
  CHECK(decoded.slots[2].used == false);
  CHECK(decoded.slots[3].used == false);
}

TEST_CASE("every slot can hold its own address") {
  SavedAddrs addrs;
  for (std::size_t i = 0; i < kAddrSlots; ++i) {
    addrs.slots[i].used = true;
    addrs.slots[i].port = static_cast<std::uint16_t>(5540 + i);
    for (std::size_t b = 0; b < kIpv6Len; ++b) {
      addrs.slots[i].ipv6[b] = static_cast<std::uint8_t>((i << 4) | b);
    }
  }
  std::uint8_t buf[kSavedAddrsSize];
  CHECK(encode_saved_addrs(addrs, buf, sizeof(buf)));

  SavedAddrs decoded;
  CHECK(decode_saved_addrs(buf, sizeof(buf), decoded));
  for (std::size_t i = 0; i < kAddrSlots; ++i) {
    CHECK(decoded.slots[i].used == true);
    CHECK(decoded.slots[i].port == 5540 + i);
    for (std::size_t b = 0; b < kIpv6Len; ++b) {
      CHECK(decoded.slots[i].ipv6[b] == static_cast<std::uint8_t>((i << 4) | b));
    }
  }
}

TEST_CASE("a blob of the wrong length is rejected") {
  SavedAddrs decoded;
  std::uint8_t buf[kSavedAddrsSize - 1] = {};
  CHECK(decode_saved_addrs(buf, sizeof(buf), decoded) == false);

  std::uint8_t buf_long[kSavedAddrsSize + 1] = {};
  CHECK(decode_saved_addrs(buf_long, sizeof(buf_long), decoded) == false);

  CHECK(decode_saved_addrs(nullptr, kSavedAddrsSize, decoded) == false);
}

TEST_CASE("a blob with the wrong magic is rejected") {
  SavedAddrs addrs;
  addrs.slots[0].used = true;
  std::uint8_t buf[kSavedAddrsSize];
  CHECK(encode_saved_addrs(addrs, buf, sizeof(buf)));
  // Mangle the magic — any drift of the schema must look like "no table" so
  // the server image boots without wrong addresses.
  buf[0] ^= 0x01;

  SavedAddrs decoded;
  CHECK(decode_saved_addrs(buf, sizeof(buf), decoded) == false);
}

TEST_CASE("a blob with a used byte outside {0,1} is rejected") {
  SavedAddrs addrs;
  std::uint8_t buf[kSavedAddrsSize];
  CHECK(encode_saved_addrs(addrs, buf, sizeof(buf)));
  // Corrupt slot 2's used byte. With 4-byte magic + 2 whole slots in front.
  buf[4 + 2 * kSavedAddrSize] = 2;

  SavedAddrs decoded;
  CHECK(decode_saved_addrs(buf, sizeof(buf), decoded) == false);
}

TEST_CASE("encode refuses a buffer that is too small") {
  SavedAddrs addrs;
  std::uint8_t buf[kSavedAddrsSize - 1];
  CHECK(encode_saved_addrs(addrs, buf, sizeof(buf)) == false);
}

TEST_CASE("a saved address survives a re-encode (the bytes are stable)") {
  SavedAddrs addrs;
  addrs.slots[0].used = true;
  addrs.slots[0].port = 5540;
  std::memcpy(addrs.slots[0].ipv6, kSampleIpv6, kIpv6Len);

  std::uint8_t a[kSavedAddrsSize];
  std::uint8_t b[kSavedAddrsSize];
  CHECK(encode_saved_addrs(addrs, a, sizeof(a)));

  SavedAddrs decoded;
  CHECK(decode_saved_addrs(a, sizeof(a), decoded));
  CHECK(encode_saved_addrs(decoded, b, sizeof(b)));
  CHECK(std::memcmp(a, b, kSavedAddrsSize) == 0);
}
