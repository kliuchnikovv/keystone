// PressCounter: turns a stream of button events into one gesture, counting repeated presses
// into a double or a triple.
//
// The device sends each press as its own event (spec §6.1): no remote we know of counts presses
// itself, so the hub does. Counting costs latency — to know a press was single you must wait out
// the window in which a second one could arrive — and a light that comes on 400 ms late is felt
// in the hand. So the delay is conditional:
//
//   `synthesize == false` (this button has no Double or Triple configured) -> fire immediately.
//   `synthesize == true`  -> hold the press, and resolve it when the window closes.
//
// A triple fires the moment the third press lands: three is the most we count, so there is
// nothing left to wait for. Anything that is not a press (a hold, a release) passes straight
// through, and flushes a press that was waiting — the person has moved on to another gesture.
//
// One counter per button entity. Time is injected; there is no clock in here.
#pragma once

#include <cstdint>

#include "core/button_map.hpp"  // Gesture, gesture_of
#include "hubproto/attrs.hpp"

namespace core {

inline constexpr std::uint32_t kMultiPressWindowMs = hubproto::attr::kButtonEventMs;  // 400

class PressCounter {
 public:
  struct Out {
    bool fire = false;
    Gesture gesture = Gesture::Press;
    bool release = false;  // the event was Release: it ends a hold and names no gesture
  };

  /** Feed one incoming event. `synthesize` is `ButtonMap::wants_synthesis` for this button. */
  Out on_event(hubproto::attr::ButtonEvent ev, bool synthesize, std::uint32_t now_ms) noexcept {
    using E = hubproto::attr::ButtonEvent;
    if (ev == E::Idle) return Out{};  // the pulse coming back, not an event of its own

    if (ev == E::Release) {
      Out rel;
      rel.fire = true;
      rel.release = true;
      rel.gesture = Gesture::Up;  // a release ends whichever hold was running; the caller knows which
      return emit(rel, now_ms);
    }

    Gesture g{};
    if (!gesture_of(ev, g)) return Out{};

    // Not a press: holds and device-sent doubles go through as they are.
    if (!counts_as_press(g)) {
      Out now;
      now.fire = true;
      now.gesture = g;
      return emit(now, now_ms);
    }

    if (!synthesize) {
      Out now;
      now.fire = true;
      now.gesture = g;
      return now;
    }

    // A press of a different key ends the run that was waiting.
    if (count_ > 0 && (g != first_ || now_ms > deadline_)) {
      Out out = flush(now_ms);
      start(g, now_ms);
      return out;
    }

    if (count_ == 0) {
      start(g, now_ms);
      return Out{};
    }

    ++count_;
    deadline_ = now_ms + kMultiPressWindowMs;
    if (count_ >= 3) {
      Out out;
      out.fire = true;
      out.gesture = Gesture::Triple;
      reset();
      return out;
    }
    return Out{};  // two so far: a third may still arrive
  }

  /** Call every loop. Drains anything that had to wait behind an earlier event, then fires the
   *  pending press once its window has closed. */
  Out on_tick(std::uint32_t now_ms) noexcept {
    if (queued_.fire) {
      const Out out = queued_;
      queued_ = Out{};
      return out;
    }
    if (count_ == 0 || now_ms < deadline_) return Out{};
    return flush(now_ms);
  }

  /** True while a press is being held back, waiting to turn out single, double or triple. An
   *  event merely queued behind one is not pending: it has already been decided. */
  bool pending() const noexcept { return count_ > 0; }

 private:
  static bool counts_as_press(Gesture g) noexcept {
    return g == Gesture::On || g == Gesture::Off || g == Gesture::Press;
  }

  void start(Gesture g, std::uint32_t now_ms) noexcept {
    first_ = g;
    count_ = 1;
    deadline_ = now_ms + kMultiPressWindowMs;
  }

  void reset() noexcept { count_ = 0; }

  /** Send `out` now, unless a press is still waiting — that one came first, so it goes first and
   *  `out` waits its turn in the single slot. Nothing is ever dropped. */
  Out emit(const Out& out, std::uint32_t now_ms) noexcept {
    const Out waiting = flush(now_ms);
    if (!waiting.fire) return out;
    queued_ = out;
    return waiting;
  }

  /** Report whatever is waiting, as what it turned out to be. */
  Out flush(std::uint32_t /*now_ms*/) noexcept {
    if (count_ == 0) return Out{};
    Out out;
    out.fire = true;
    out.gesture = count_ >= 2 ? Gesture::Double : first_;
    reset();
    return out;
  }

  Out queued_{};
  Gesture first_ = Gesture::Press;
  std::uint8_t count_ = 0;
  std::uint32_t deadline_ = 0;
};

}  // namespace core
