#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "core/group_table.hpp"
#include "doctest/doctest.h"

using core::GroupTable;

namespace {

using Table = GroupTable<16, 8>;

int add(Table& t, const char* name, std::initializer_list<std::uint16_t> members,
        bool visible = true, const char* room = "") {
  std::vector<std::uint16_t> m(members);
  return t.put(0, name, visible, room, m.data(), m.size());
}

}  // namespace

TEST_CASE("GroupTable keeps a group and gives it a stable id") {
  Table t;
  const int slot = add(t, "Lights", {0x0100, 0x0101}, true, "Office");
  REQUIRE(slot >= 0);
  const std::uint8_t id = t.id_at(slot);
  CHECK(id != 0);

  const auto* g = t.find_by_id(id);
  REQUIRE(g != nullptr);
  CHECK(std::strcmp(g->name, "Lights") == 0);
  CHECK(std::strcmp(g->room, "Office") == 0);
  CHECK(g->visible);
  CHECK(g->count == 2);
  CHECK(g->members[0] == 0x0100);
  CHECK(g->members[1] == 0x0101);
  CHECK(t.active_count() == 1);
}

TEST_CASE("GroupTable replaces a group by id and keeps that id") {
  Table t;
  const std::uint8_t id = t.id_at(add(t, "Lights", {0x0100}));
  const std::uint16_t members[] = {0x0100, 0x0102, 0x0103};
  REQUIRE(t.put(id, "Lamps", true, "Hall", members, 3) >= 0);

  CHECK(t.active_count() == 1);
  const auto* g = t.find_by_id(id);
  REQUIRE(g != nullptr);
  CHECK(std::strcmp(g->name, "Lamps") == 0);
  CHECK(g->count == 3);
}

TEST_CASE("GroupTable refuses an empty member list and more than 8") {
  Table t;
  const std::uint16_t members[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  CHECK(t.put(0, "Lights", true, "", members, 0) < 0);
  CHECK(t.put(0, "Lights", true, "", nullptr, 2) < 0);
  CHECK(t.put(0, "Lights", true, "", members, 9) < 0);
  CHECK(t.put(0, "Lights", true, "", members, 8) >= 0);
  // An id that names no group is not a licence to create one under that id.
  CHECK(t.put(77, "Other", true, "", members, 2) < 0);
}

TEST_CASE("GroupTable refuses a visible group with no name, and allows an invisible one") {
  Table t;
  const std::uint16_t members[] = {0x0100};
  CHECK(t.put(0, "", true, "", members, 1) < 0);
  CHECK(t.put(0, nullptr, true, "", members, 1) < 0);
  const int slot = t.put(0, "", false, "", members, 1);
  REQUIRE(slot >= 0);
  CHECK_FALSE(t.get(static_cast<std::size_t>(slot))->visible);

  // A name longer than the field is refused rather than silently cut.
  char too_long[Table::kNameCap + 4];
  std::memset(too_long, 'a', sizeof(too_long) - 1);
  too_long[sizeof(too_long) - 1] = '\0';
  CHECK(t.put(0, too_long, true, "", members, 1) < 0);
}

TEST_CASE("GroupTable fills up at 16 groups") {
  Table t;
  const std::uint16_t members[] = {0x0100};
  for (std::size_t i = 0; i < 16; ++i) {
    char name[8];
    std::snprintf(name, sizeof(name), "g%u", static_cast<unsigned>(i));
    REQUIRE(t.put(0, name, true, "", members, 1) >= 0);
  }
  CHECK(t.active_count() == 16);
  CHECK(t.put(0, "one_more", true, "", members, 1) < 0);
}

TEST_CASE("GroupTable hands out the id of a deleted group last") {
  // Ids reach keys: a key stores the id, not the group. Reusing the id of a group that was
  // just deleted would silently point that key at whatever is created next.
  Table t;
  const std::uint8_t first = t.id_at(add(t, "one", {0x0100}));
  add(t, "two", {0x0101});
  add(t, "three", {0x0102});
  REQUIRE(t.remove(first));

  const std::uint8_t fresh = t.id_at(add(t, "four", {0x0103}));
  CHECK(fresh != first);
  CHECK(t.find_by_id(first) == nullptr);
}

TEST_CASE("GroupTable does not hand out the id of the group deleted last") {
  // Deleting the *highest* id is the case that bites: a ceiling derived from the active groups
  // drops back, and the next group is created under the dead id — whereupon a key still holding
  // that id switches a group its owner never pointed it at.
  Table t;
  add(t, "one", {0x0100});
  const std::uint8_t top = t.id_at(add(t, "two", {0x0101}));
  REQUIRE(t.remove(top));
  CHECK(t.id_at(add(t, "three", {0x0102})) != top);

  // The same across a reload: the hub reboots between the delete and the next group.
  Table u;
  const std::uint8_t only = u.id_at(add(u, "only", {0x0100}));
  REQUIRE(u.remove(only));
  add(u, "filler", {0x0101});
  std::uint8_t buf[Table::kHeaderSize + 16 * Table::kEntryWire];
  const std::size_t len = u.save(buf, sizeof(buf));
  REQUIRE(len > 0);
  Table back;
  REQUIRE(back.load(buf, len));
  CHECK(back.id_at(add(back, "after reboot", {0x0102})) != only);
}

TEST_CASE("an empty table still remembers which ids it has handed out") {
  // The hub writes the blob whenever the table changes, the last group included. If an empty
  // table saved nothing, the next boot would start handing out ids from the beginning, and a
  // key still holding the old id would switch the first group made after that.
  Table t;
  const std::uint8_t first = t.id_at(add(t, "one", {0x0100}));
  REQUIRE(t.remove(first));
  REQUIRE(t.active_count() == 0);

  std::uint8_t buf[Table::kHeaderSize + 16 * Table::kEntryWire];
  const std::size_t len = t.save(buf, sizeof(buf));
  REQUIRE(len == Table::kHeaderSize);

  Table back;
  REQUIRE(back.load(buf, len));
  CHECK(back.active_count() == 0);
  CHECK(back.id_at(add(back, "after reboot", {0x0100})) != first);
}

TEST_CASE("GroupTable drops a device from every group") {
  Table t;
  const std::uint8_t a = t.id_at(add(t, "one", {0x0100, 0x0101}));
  const std::uint8_t b = t.id_at(add(t, "two", {0x0101, 0x0102}));

  CHECK(t.drop_member(0x0101));
  CHECK_FALSE(t.drop_member(0x0101));  // nothing left to drop
  CHECK(t.find_by_id(a)->count == 1);
  CHECK(t.find_by_id(a)->members[0] == 0x0100);
  CHECK(t.find_by_id(b)->count == 1);
  CHECK(t.find_by_id(b)->members[0] == 0x0102);
}

TEST_CASE("GroupTable deletes a group that lost its last member") {
  Table t;
  const std::uint8_t id = t.id_at(add(t, "one", {0x0100}));
  CHECK(t.drop_member(0x0100));
  CHECK(t.find_by_id(id) == nullptr);
  CHECK(t.active_count() == 0);
}

TEST_CASE("GroupTable says who holds a device") {
  Table t;
  add(t, "seen", {0x0100}, true);
  add(t, "", {0x0101}, false);
  CHECK(t.holds(0x0100, false));
  CHECK(t.holds(0x0100, true));
  CHECK(t.holds(0x0101, false));
  CHECK_FALSE(t.holds(0x0101, true));  // only an invisible group has it
  CHECK_FALSE(t.holds(0x0999, false));
}

TEST_CASE("GroupTable survives save and load") {
  Table t;
  const std::uint8_t a = t.id_at(add(t, "Living room", {0x0100, 0x0101}, true, "Hall"));
  const std::uint8_t b = t.id_at(add(t, "", {0x0102}, false, ""));

  std::uint8_t buf[Table::kHeaderSize + 16 * Table::kEntryWire];
  const std::size_t len = t.save(buf, sizeof(buf));
  REQUIRE(len > 0);

  Table back;
  REQUIRE(back.load(buf, len));
  CHECK(back.active_count() == 2);
  const auto* ga = back.find_by_id(a);
  REQUIRE(ga != nullptr);
  CHECK(std::strcmp(ga->name, "Living room") == 0);
  CHECK(std::strcmp(ga->room, "Hall") == 0);
  CHECK(ga->visible);
  CHECK(ga->count == 2);
  CHECK(ga->members[1] == 0x0101);
  const auto* gb = back.find_by_id(b);
  REQUIRE(gb != nullptr);
  CHECK_FALSE(gb->visible);
  CHECK(gb->name[0] == '\0');

  // A buffer too small for the blob writes nothing rather than half of it.
  std::uint8_t tiny[4];
  CHECK(t.save(tiny, sizeof(tiny)) == 0);
}

TEST_CASE("GroupTable load rejects a bad blob and leaves the table empty") {
  Table good;
  add(good, "one", {0x0100, 0x0101});
  std::uint8_t buf[Table::kHeaderSize + 16 * Table::kEntryWire];
  const std::size_t len = good.save(buf, sizeof(buf));
  REQUIRE(len > 0);

  auto refused = [&](const std::uint8_t* p, std::size_t n) {
    Table t;
    CHECK_FALSE(t.load(p, n));
    CHECK(t.active_count() == 0);
  };

  refused(nullptr, 0);
  refused(buf, 0);
  refused(buf, Table::kHeaderSize - 1);

  std::uint8_t bad[sizeof(buf)];
  std::memcpy(bad, buf, len);
  bad[0] ^= 0xFF;  // another magic
  refused(bad, len);

  std::memcpy(bad, buf, len);
  bad[2] = 99;  // another version
  refused(bad, len);

  std::memcpy(bad, buf, len);
  refused(bad, len - 1);  // truncated

  std::memcpy(bad, buf, len);
  bad[4] = 99;  // more groups than the table holds
  refused(bad, len);

  std::memcpy(bad, buf, len);
  bad[Table::kHeaderSize + 2 + Table::kNameCap + Table::kRoomCap + Table::kIconCap] = 99;  // count > MaxMembers
  refused(bad, len);

  std::memcpy(bad, buf, len);
  bad[Table::kHeaderSize] = 0;  // id 0 is "no group"
  refused(bad, len);

  // A table that already holds groups is left alone by a refused load.
  Table t;
  add(t, "kept", {0x0100});
  std::memcpy(bad, buf, len);
  bad[2] = 99;
  CHECK_FALSE(t.load(bad, len));
  CHECK(t.active_count() == 1);
}

TEST_CASE("GroupTable keeps what the group is, and refuses a slug it could not give back") {
  Table t;
  std::uint16_t m[] = {0x0100, 0x0101};
  REQUIRE(t.put(0, "Lamps", true, "Office", m, 2, "lamp") >= 0);
  const auto* g = t.get(0);
  REQUIRE(g != nullptr);
  CHECK(std::strcmp(g->icon, "lamp") == 0);

  // The same rule the devices' icons follow: a slug that needs quoting anywhere is refused here,
  // not stored and handed back as something the app cannot draw.
  CHECK(t.put(0, "Bad", true, "", m, 2, "Lamp") < 0);
  CHECK(t.put(0, "Bad", true, "", m, 2, "christmas tree") < 0);
  CHECK(t.put(0, "Bad", true, "", m, 2, "washing-machine-x") < 0);
  CHECK(t.active_count() == 1);

  // Nothing said is "no picture", not an error: a group made before anyone chose one.
  REQUIRE(t.put(0, "Plain", true, "", m, 2) >= 0);
  CHECK(t.get(1)->icon[0] == '\0');
}

TEST_CASE("GroupTable carries the icon through save and load") {
  Table t;
  std::uint16_t m[] = {0x0100};
  REQUIRE(t.put(0, "Lamps", true, "Office", m, 1, "lamp") >= 0);
  REQUIRE(t.put(0, "Tree", true, "Hall", m, 1, "christmas-tree") >= 0);

  std::uint8_t buf[Table::kHeaderSize + 16 * Table::kEntryWire];
  const std::size_t len = t.save(buf, sizeof(buf));
  REQUIRE(len > 0);

  Table back;
  REQUIRE(back.load(buf, len));
  REQUIRE(back.active_count() == 2);
  CHECK(std::strcmp(back.get(0)->icon, "lamp") == 0);
  CHECK(std::strcmp(back.get(1)->icon, "christmas-tree") == 0);
}

TEST_CASE("GroupTable still loads a blob written before groups had an icon") {
  // Hand-built v1 blob: the same entry without the icon field. A hub that updates must keep the
  // groups it had — losing them would also break the remote keys that point at their ids.
  constexpr std::size_t kEntry = Table::kEntryWireV1;
  std::uint8_t buf[Table::kHeaderSize + 2 * kEntry] = {};
  buf[0] = 0x52;  // 'GR', little-endian
  buf[1] = 0x47;
  buf[2] = Table::kVersionNoIcon;
  buf[3] = 7;  // the last id handed out
  buf[4] = 1;  // one group
  std::size_t off = Table::kHeaderSize;
  buf[off] = 7;
  buf[off + 1] = 1;  // visible
  std::memcpy(buf + off + 2, "Lamps", 5);
  std::memcpy(buf + off + 2 + Table::kNameCap, "Office", 6);
  buf[off + 2 + Table::kNameCap + Table::kRoomCap] = 1;  // one member
  buf[off + 3 + Table::kNameCap + Table::kRoomCap] = 0x00;
  buf[off + 4 + Table::kNameCap + Table::kRoomCap] = 0x01;  // 0x0100

  Table t;
  REQUIRE(t.load(buf, Table::kHeaderSize + kEntry));
  REQUIRE(t.active_count() == 1);
  const auto* g = t.get(0);
  REQUIRE(g != nullptr);
  CHECK(g->id == 7);
  CHECK(std::strcmp(g->name, "Lamps") == 0);
  CHECK(std::strcmp(g->room, "Office") == 0);
  CHECK(g->count == 1);
  CHECK(g->members[0] == 0x0100);
  CHECK(g->icon[0] == '\0');  // nobody had chosen one yet

  // And it is written back in the new shape, icon and all.
  std::uint16_t m[] = {0x0100};
  REQUIRE(t.put(7, "Lamps", true, "Office", m, 1, "lamp") >= 0);
  std::uint8_t out[Table::kHeaderSize + 16 * Table::kEntryWire];
  const std::size_t len = t.save(out, sizeof(out));
  REQUIRE(len == Table::kHeaderSize + Table::kEntryWire);
  Table back;
  REQUIRE(back.load(out, len));
  CHECK(std::strcmp(back.get(0)->icon, "lamp") == 0);
}

// ---- which way a group goes, and who hears about it ------------------------------------------

namespace {

// What the hub knows about the members, as the registry would answer: a device missing from the
// map has no value yet (the chip has not reported since the hub came up).
struct Knowledge {
  std::vector<std::pair<std::uint16_t, bool>> on;
  bool operator()(std::uint16_t entity, bool& out) const {
    for (const auto& kv : on) {
      if (kv.first == entity) {
        out = kv.second;
        return true;
      }
    }
    return false;
  }
};

const Table::Group& one(Table& t, std::initializer_list<std::uint16_t> members) {
  const int slot = add(t, "g", members);
  return *t.get(static_cast<std::size_t>(slot));
}

}  // namespace

TEST_CASE("a group with one lamp on goes off") {
  Table t;
  const auto& g = one(t, {0x0100, 0x0101});
  const Knowledge k{{{0x0100, true}, {0x0101, false}}};
  CHECK_FALSE(core::group_target(g, core::GroupOp::Toggle, k));
}

TEST_CASE("a group with every lamp off goes on") {
  Table t;
  const auto& g = one(t, {0x0100, 0x0101});
  const Knowledge k{{{0x0100, false}, {0x0101, false}}};
  CHECK(core::group_target(g, core::GroupOp::Toggle, k));
}

TEST_CASE("a group whose state is unknown goes off") {
  // After the hub reboots nothing is known. Going on would light the whole house at night;
  // going off is the safer way to be wrong.
  Table t;
  const auto& g = one(t, {0x0100, 0x0101});
  const Knowledge nothing{};
  CHECK_FALSE(core::group_target(g, core::GroupOp::Toggle, nothing));

  // One known-off member does not make the unknown one count as off.
  const Knowledge half{{{0x0100, false}}};
  CHECK_FALSE(core::group_target(g, core::GroupOp::Toggle, half));
}

TEST_CASE("On and Off ignore the current state") {
  Table t;
  const auto& g = one(t, {0x0100});
  const Knowledge on{{{0x0100, true}}};
  const Knowledge off{{{0x0100, false}}};
  CHECK(core::group_target(g, core::GroupOp::On, on));
  CHECK(core::group_target(g, core::GroupOp::On, off));
  CHECK_FALSE(core::group_target(g, core::GroupOp::Off, on));
  CHECK_FALSE(core::group_target(g, core::GroupOp::Off, off));
}

TEST_CASE("apply_group skips a device that is already there") {
  Table t;
  const auto& g = one(t, {0x0100, 0x0101});
  const Knowledge k{{{0x0100, true}, {0x0101, false}}};
  std::vector<std::uint16_t> sent;
  const std::size_t n = core::apply_group(g, false, k, [&](std::uint16_t e) {
    sent.push_back(e);
    return true;
  });
  CHECK(n == 1);
  REQUIRE(sent.size() == 1);
  CHECK(sent[0] == 0x0100);  // the one that is on; the other is already off
}

TEST_CASE("apply_group commands a device whose state is unknown") {
  Table t;
  const auto& g = one(t, {0x0100});
  const Knowledge nothing{};
  std::vector<std::uint16_t> sent;
  const std::size_t n = core::apply_group(g, true, nothing, [&](std::uint16_t e) {
    sent.push_back(e);
    return true;
  });
  CHECK(n == 1);
  CHECK(sent.size() == 1);
}

TEST_CASE("apply_group skips a member the hub no longer knows") {
  // A device can go between the group being saved and the key being pressed. The rest must
  // still switch, and the count must say what really went out.
  Table t;
  const auto& g = one(t, {0x0100, 0x0101, 0x0102});
  const Knowledge nothing{};
  std::vector<std::uint16_t> tried;
  const std::size_t n = core::apply_group(g, true, nothing, [&](std::uint16_t e) {
    tried.push_back(e);
    return e != 0x0101;  // 0x0101 has gone
  });
  CHECK(n == 2);
  CHECK(tried.size() == 3);
}

TEST_CASE("GroupTable takes a name of thirty bytes") {
  // The hub's rule for a name a person types is 15 code points and 30 bytes — the same rule
  // name.set uses. Fifteen Cyrillic letters are 30 bytes, and a Russian home names its
  // groups in Russian, so a table that stops short of the rule rejects an ordinary name.
  Table t;
  const std::uint16_t m[] = {0x0100};
  CHECK(t.put(0, "Лампы в спальне", true, "", m, 1) >= 0);
}

TEST_CASE("GroupTable takes a room of thirty bytes") {
  Table t;
  const std::uint16_t m[] = {0x0100};
  CHECK(t.put(0, "Lamps", true, "Лампы в спальне", m, 1) >= 0);
}

TEST_CASE("GroupTable::bump_last_id stops a referenced id being handed out again") {
  // A corrupt groups blob is ignored, but the keys that point at those groups are in a blob of
  // their own and survive. Without a floor the next group takes id 1 and a key starts switching
  // a group its owner never chose.
  Table t;
  t.bump_last_id(7);
  const std::uint16_t m[] = {0x0100};
  const int slot = t.put(0, "Lamps", true, "", m, 1);
  REQUIRE(slot >= 0);
  CHECK(t.id_at(static_cast<std::size_t>(slot)) == 8);
}

TEST_CASE("sweep_orphan_groups spares the group a request has just made") {
  // The app makes an invisible group and then asks for it to be put on a key. Between those two
  // requests no key points at it — a sweep that does not know this deletes it at once and the
  // key can never be given anything.
  Table t;
  const std::uint16_t m[] = {0x0100};
  const int fresh = t.put(0, "", false, "", m, 1);
  REQUIRE(fresh >= 0);
  const std::uint8_t id = t.id_at(static_cast<std::size_t>(fresh));
  const auto used_by_nobody = [](std::uint8_t) { return false; };

  CHECK_FALSE(core::sweep_orphan_groups(t, used_by_nobody, id));
  CHECK(t.find_by_id(id) != nullptr);

  // Once the second request has had its chance, the same group is litter nobody can see.
  CHECK(core::sweep_orphan_groups(t, used_by_nobody, 0));
  CHECK(t.find_by_id(id) == nullptr);
}

TEST_CASE("sweep_orphan_groups leaves a group a key points at, and one a person can see") {
  Table t;
  const std::uint16_t m[] = {0x0100};
  const int keyed = t.put(0, "", false, "", m, 1);
  const int seen = t.put(0, "Lamps", true, "", m, 1);
  REQUIRE(keyed >= 0);
  REQUIRE(seen >= 0);
  const std::uint8_t keyed_id = t.id_at(static_cast<std::size_t>(keyed));
  CHECK_FALSE(core::sweep_orphan_groups(t, [&](std::uint8_t i) { return i == keyed_id; }, 0));
  CHECK(t.find_by_id(keyed_id) != nullptr);
  CHECK(t.find_by_id(t.id_at(static_cast<std::size_t>(seen))) != nullptr);
}
