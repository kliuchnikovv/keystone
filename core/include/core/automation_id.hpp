// IdSpace: the numbers automations are addressed by.
//
// Rules, schedules and timers used to be addressed by their slot index, so
// "rule 2" and "schedule 2" were different things and deleting one renumbered
// the rest — an id the app had just shown the person could, a second later,
// mean a different automation. Numbers are now handed out from ONE space
// shared by the three tables, and are not reused when the last automation is
// deleted, so a client holding an id either finds it or finds nothing.
//
// The counter lives in each blob's header; `set_last` restores it at boot and
// `observe` takes in the numbers read from the records themselves, so a blob
// written by an older build (whose records carry no counter) still cannot
// collide with what is handed out afterwards.
#pragma once

#include <cstddef>
#include <cstdint>

namespace core {

// Room for a name of 15 code points (Cyrillic counts one each) plus the
// terminator — the same ceiling core::valid_entity_name puts on a device name.
inline constexpr std::size_t kAutomationNameCap = 31;

class IdSpace {
 public:
  using InUseFn = bool (*)(void* ctx, std::uint8_t id);

  // A number read from a stored record.
  void observe(std::uint8_t id) noexcept {
    if (id > last_) last_ = id;
  }

  std::uint8_t last() const noexcept { return last_; }
  void set_last(std::uint8_t v) noexcept { last_ = v; }

  // The next free number, or 0 when all 255 are taken.
  std::uint8_t alloc(InUseFn in_use, void* ctx) noexcept {
    std::uint8_t id = last_;
    for (int tried = 0; tried < 255; ++tried) {
      id = static_cast<std::uint8_t>(id + 1);
      if (id == 0) id = 1;  // 0 means "no automation"
      if (in_use != nullptr && in_use(ctx, id)) continue;
      last_ = id;
      return id;
    }
    return 0;
  }

 private:
  std::uint8_t last_ = 0;
};

}  // namespace core
