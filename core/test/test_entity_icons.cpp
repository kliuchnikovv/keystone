#include <doctest/doctest.h>

#include <cstring>
#include <string>

#include "core/entity_icons.hpp"

TEST_CASE("EntityIcons: a device gets a purpose and loses it again") {
  core::EntityIcons<4> icons;

  CHECK(icons.size() == 0);
  CHECK(icons.get_icon(0x0100) == nullptr);

  CHECK(icons.set_icon(0x0100, "kettle"));
  CHECK(icons.size() == 1);
  CHECK(std::string(icons.get_icon(0x0100)) == "kettle");

  // Two sockets can hold the same kind of thing: unlike a name, a purpose is shared.
  CHECK(icons.set_icon(0x0101, "kettle"));
  CHECK(icons.size() == 2);

  // The person moves the kettle and plugs a heater in instead.
  CHECK(icons.set_icon(0x0100, "heater"));
  CHECK(icons.size() == 2);
  CHECK(std::string(icons.get_icon(0x0100)) == "heater");

  CHECK(icons.clear_icon(0x0100));
  CHECK(icons.size() == 1);
  CHECK(icons.get_icon(0x0100) == nullptr);
  CHECK_FALSE(icons.clear_icon(0x0100));
}

TEST_CASE("valid_icon_slug: lower-case, a letter first, no trailing dash") {
  CHECK(core::valid_icon_slug("kettle"));
  CHECK(core::valid_icon_slug("air-conditioner"));  // 15 bytes, the longest allowed
  CHECK(core::valid_icon_slug("printer3d"));
  CHECK_FALSE(core::valid_icon_slug(nullptr));
  CHECK_FALSE(core::valid_icon_slug(""));
  CHECK_FALSE(core::valid_icon_slug("Kettle"));          // upper case
  CHECK_FALSE(core::valid_icon_slug("3d-printer"));      // starts with a digit
  CHECK_FALSE(core::valid_icon_slug("-kettle"));         // starts with a dash
  CHECK_FALSE(core::valid_icon_slug("kettle-"));         // ends with a dash
  CHECK_FALSE(core::valid_icon_slug("tea kettle"));      // a space
  CHECK_FALSE(core::valid_icon_slug("чайник"));          // not ASCII
  CHECK_FALSE(core::valid_icon_slug("kettle_electric")); // underscore
  CHECK_FALSE(core::valid_icon_slug("washing-machine-x"));  // 17 bytes
}

TEST_CASE("EntityIcons refuses what is not a slug, and fills up") {
  core::EntityIcons<2> icons;
  CHECK_FALSE(icons.set_icon(0x0100, ""));
  CHECK_FALSE(icons.set_icon(0x0100, nullptr));
  CHECK_FALSE(icons.set_icon(0x0100, "Kettle"));
  CHECK(icons.size() == 0);

  CHECK(icons.set_icon(0x0100, "kettle"));
  CHECK(icons.set_icon(0x0101, "fan"));
  // Full: a device already in the table may still change its mind.
  CHECK_FALSE(icons.set_icon(0x0102, "lamp"));
  CHECK(icons.set_icon(0x0100, "lamp"));
  CHECK(std::string(icons.get_icon(0x0100)) == "lamp");
}

TEST_CASE("EntityIcons survives a save and load round trip") {
  core::EntityIcons<8> icons;
  CHECK(icons.set_icon(0x0100, "kettle"));
  CHECK(icons.set_icon(0x0200, "garland"));
  CHECK(icons.set_icon(0x0300, "air-conditioner"));

  std::uint8_t buf[512] = {};
  const std::size_t written = icons.save(buf, sizeof(buf));
  CHECK(written == icons.serialized_size());
  CHECK(written > 0);

  core::EntityIcons<8> back;
  CHECK(back.load(buf, written));
  CHECK(back.size() == 3);
  CHECK(std::string(back.get_icon(0x0100)) == "kettle");
  CHECK(std::string(back.get_icon(0x0200)) == "garland");
  CHECK(std::string(back.get_icon(0x0300)) == "air-conditioner");

  // An empty table saves a header and loads back empty.
  core::EntityIcons<8> none;
  const std::size_t n = none.save(buf, sizeof(buf));
  CHECK(n == core::EntityIcons<8>::kHeaderSize);
  core::EntityIcons<8> back2;
  CHECK(back2.load(buf, n));
  CHECK(back2.size() == 0);
}

TEST_CASE("EntityIcons: a corrupt blob leaves the table empty") {
  core::EntityIcons<8> icons;
  CHECK(icons.set_icon(0x0100, "kettle"));
  std::uint8_t buf[512] = {};
  const std::size_t written = icons.save(buf, sizeof(buf));

  core::EntityIcons<8> back;
  CHECK_FALSE(back.load(nullptr, written));
  CHECK_FALSE(back.load(buf, 3));  // shorter than the header

  std::uint8_t bad[512] = {};
  std::memcpy(bad, buf, written);
  bad[0] ^= 0xFF;  // wrong magic
  CHECK_FALSE(back.load(bad, written));

  std::memcpy(bad, buf, written);
  bad[2] = 42;  // a version from the future
  CHECK_FALSE(back.load(bad, written));

  std::memcpy(bad, buf, written);
  bad[4] = 99;  // more entries than the blob holds
  CHECK_FALSE(back.load(bad, written));

  // A slug that is no longer a slug (a flipped byte in the text) is refused as a
  // whole table: half a table is worse than none.
  std::memcpy(bad, buf, written);
  bad[core::EntityIcons<8>::kHeaderSize + 2] = ' ';
  CHECK_FALSE(back.load(bad, written));
  CHECK(back.size() == 0);

  // It does not fit into a buffer that is too small.
  std::uint8_t tiny[4] = {};
  CHECK(icons.save(tiny, sizeof(tiny)) == 0);
}
