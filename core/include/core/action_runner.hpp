// ActionRunner: the one place that decides what an automation's actions mean in
// time — what goes out now, what waits, and what is taken back.
//
// Rules, schedules and timers all hand their list here, so "fire" means the same
// thing whichever kind it was; an inexplicable difference between them is exactly
// what this rework is for. The rules are:
//
//   * every action with delay_s == 0 is sent in the order it was written;
//   * every other action is armed in the pending table, tagged with this
//     automation's id;
//   * a new firing takes back whatever this automation was still waiting on —
//     re-triggering restarts the countdown, it does not stack a second one;
//   * an action that cannot be taken (its device is gone, the table is full) is
//     REPORTED, never dropped in silence: a light that quietly never turns off
//     is worse than one that says why.
//
// The runner knows nothing of registries, scenes or radios: `SendFn` does the
// sending and answers whether the target was still there.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/action_list.hpp"

namespace core {

enum class ActionFail : std::uint8_t {
  NoRoom,   // the pending table is full
  GoneAway  // the target is no longer something the hub can command
};

template <typename Pending>
class ActionRunner {
 public:
  // Send this action now. False means the target is gone.
  using SendFn = bool (*)(void* ctx, const Action& a);
  using FailFn = void (*)(void* ctx, const Action& a, ActionFail why);

  ActionRunner(Pending& pending, SendFn send, void* send_ctx) noexcept
      : pending_(pending), send_(send), send_ctx_(send_ctx) {}

  void set_fail_hook(FailFn fn, void* ctx) noexcept {
    fail_ = fn;
    fail_ctx_ = ctx;
  }

  // Run `list` for automation `id`. Returns how many actions were armed for
  // later. `visible` and `name` describe a timer the person made, whose pending
  // rows ARE the automation and get a card in the app.
  std::size_t run(std::uint8_t id, bool visible, const char* name, const ActionList& list,
                  std::uint32_t now_ms, std::uint64_t now_epoch_s) noexcept {
    pending_.cancel_owner(id);
    std::size_t armed = 0;
    for (std::uint8_t i = 0; i < list.count; ++i) {
      const Action& a = list.items[i];
      if (a.delay_s == 0) {
        fire(a);
        continue;
      }
      if (pending_.arm(id, visible, name, a, now_ms, now_epoch_s) < 0) {
        report(a, ActionFail::NoRoom);
        continue;
      }
      ++armed;
    }
    return armed;
  }

  // Forget everything this automation is still waiting on: it was edited,
  // switched off or deleted.
  void cancel(std::uint8_t id) noexcept { pending_.cancel_owner(id); }

  // Its moment came: send it, or say why it could not be sent.
  void fire(const Action& a) noexcept {
    if (send_ == nullptr || !send_(send_ctx_, a)) report(a, ActionFail::GoneAway);
  }

 private:
  void report(const Action& a, ActionFail why) noexcept {
    if (fail_ != nullptr) fail_(fail_ctx_, a, why);
  }

  Pending& pending_;
  SendFn send_;
  void* send_ctx_;
  FailFn fail_ = nullptr;
  void* fail_ctx_ = nullptr;
};

}  // namespace core
