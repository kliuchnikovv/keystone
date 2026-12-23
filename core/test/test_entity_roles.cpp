#include <doctest/doctest.h>

#include <cstring>
#include <string>
#include <vector>

#include "core/app_requests.hpp"
#include "core/entity_roles.hpp"

TEST_CASE("EntityRoles: a device gets a role, changes it, and loses it again") {
  core::EntityRoles<4, 16> roles;

  CHECK(roles.size() == 0);
  CHECK(roles.get_role(0x0100) == nullptr);

  CHECK(roles.set_role(0x0100, "kettle"));
  CHECK(roles.size() == 1);
  CHECK(std::string(roles.get_role(0x0100)) == "kettle");

  // Two sockets can hold the same kind of appliance: a role is not a name.
  CHECK(roles.set_role(0x0101, "kettle"));
  CHECK(roles.size() == 2);

  // The person re-purposes the socket.
  CHECK(roles.set_role(0x0100, "string_lights"));
  CHECK(roles.size() == 2);
  CHECK(std::string(roles.get_role(0x0100)) == "string_lights");

  CHECK(roles.clear_role(0x0100));
  CHECK(roles.size() == 1);
  CHECK(roles.get_role(0x0100) == nullptr);
  CHECK_FALSE(roles.clear_role(0x0100));
}

TEST_CASE("EntityRoles refuses an empty or too long slug, and a full table") {
  core::EntityRoles<2, 8> roles;
  CHECK_FALSE(roles.set_role(0x0100, ""));
  CHECK_FALSE(roles.set_role(0x0100, nullptr));
  CHECK_FALSE(roles.set_role(0x0100, "123456789"));  // 9 bytes in an 8-byte field
  CHECK(roles.size() == 0);

  CHECK(roles.set_role(0x0100, "lamp"));
  CHECK(roles.set_role(0x0101, "fan"));
  CHECK_FALSE(roles.set_role(0x0102, "tv"));  // full
  // A device already in the table still changes its role when it is full.
  CHECK(roles.set_role(0x0101, "heater"));
  CHECK(std::string(roles.get_role(0x0101)) == "heater");
}

TEST_CASE("EntityRoles survives a save and load") {
  core::EntityRoles<8, 16> roles;
  CHECK(roles.set_role(0x0100, "string_lights"));
  CHECK(roles.set_role(0x0300, "aquarium"));

  std::vector<std::uint8_t> buf(roles.serialized_size());
  CHECK(roles.save(buf.data(), buf.size()) == buf.size());

  core::EntityRoles<8, 16> back;
  CHECK(back.load(buf.data(), buf.size()));
  CHECK(back.size() == 2);
  CHECK(std::string(back.get_role(0x0100)) == "string_lights");
  CHECK(std::string(back.get_role(0x0300)) == "aquarium");

  // A buffer one byte short is not written at all.
  std::vector<std::uint8_t> tight(buf.size() - 1);
  CHECK(roles.save(tight.data(), tight.size()) == 0);
}

TEST_CASE("EntityRoles: a corrupt blob leaves the table empty") {
  core::EntityRoles<8, 16> roles;
  CHECK(roles.set_role(0x0100, "lamp"));
  std::vector<std::uint8_t> buf(roles.serialized_size());
  CHECK(roles.save(buf.data(), buf.size()) == buf.size());

  core::EntityRoles<8, 16> back;
  CHECK_FALSE(back.load(nullptr, 0));
  CHECK_FALSE(back.load(buf.data(), 3));  // shorter than the header

  auto bad_magic = buf;
  bad_magic[0] ^= 0xFF;
  CHECK_FALSE(back.load(bad_magic.data(), bad_magic.size()));

  auto bad_version = buf;
  bad_version[2] = 99;
  CHECK_FALSE(back.load(bad_version.data(), bad_version.size()));

  auto truncated = buf;
  truncated.pop_back();
  CHECK_FALSE(back.load(truncated.data(), truncated.size()));
  CHECK(back.size() == 0);

  // More entries than the table can hold: refused whole, not half-read.
  auto too_many = buf;
  too_many[4] = 99;
  CHECK_FALSE(back.load(too_many.data(), too_many.size()));
  CHECK(back.size() == 0);
}

TEST_CASE("EntityRoles: the table can be walked") {
  core::EntityRoles<4, 16> roles;
  CHECK(roles.set_role(0x0100, "lamp"));
  CHECK(roles.set_role(0x0101, "fan"));

  std::uint16_t id = 0;
  const char* role = nullptr;
  CHECK(roles.entry_at(0, id, role));
  CHECK(id == 0x0100);
  CHECK(std::string(role) == "lamp");
  CHECK(roles.entry_at(1, id, role));
  CHECK(id == 0x0101);
  CHECK_FALSE(roles.entry_at(2, id, role));
}

TEST_CASE("A role slug is machine-readable: lower case, digits and underscores") {
  CHECK(core::app::valid_role_slug("lamp"));
  CHECK(core::app::valid_role_slug("string_lights"));
  CHECK(core::app::valid_role_slug("heater2"));

  CHECK_FALSE(core::app::valid_role_slug(nullptr));
  CHECK_FALSE(core::app::valid_role_slug(""));
  CHECK_FALSE(core::app::valid_role_slug("Lamp"));          // the app holds the words, not the hub
  CHECK_FALSE(core::app::valid_role_slug("string lights"));  // no spaces
  CHECK_FALSE(core::app::valid_role_slug("string-lights"));  // no dashes
  CHECK_FALSE(core::app::valid_role_slug("2fan"));           // starts with a letter
  CHECK_FALSE(core::app::valid_role_slug("christmas_lights_tree"));  // 21 > 15 bytes
  CHECK(core::app::valid_role_slug("abcdefghijklmno"));      // exactly 15
  CHECK_FALSE(core::app::valid_role_slug("abcdefghijklmnop"));
}
