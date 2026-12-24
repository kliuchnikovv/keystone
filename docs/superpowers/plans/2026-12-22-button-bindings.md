# Button Bindings Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A physical Zigbee remote (IKEA RODRET) can be told, in the app, what each of its presses does — including double and triple press, dim-while-held, and a direct Zigbee binding that keeps working when the hub is down.

**Architecture:** A new portable core table (`ButtonMap`) owns "(button, gesture) → function", in the shape the project already uses for scenes, timers and schedules. Double/triple press is synthesized on the brain by a portable counter and re-published on the bus as an ordinary `STATE(event=…)`, so rules, history, the app and the Matter bridge see it for free. Direct binding is a new bus message to the Zigbee coordinator, queued until the sleepy remote is awake.

**Tech Stack:** C++17 (portable `core/`, `libhubproto`; doctest host tests), ESP-IDF 5.5 (`brain-s3`, `zigbee-c6`), TypeScript + React Native/Expo (app; vitest).

**Spec:** [docs/superpowers/specs/2026-12-22-button-bindings-design.md](../specs/2026-12-22-button-bindings-design.md)

## Global Constraints

- `core/` and `libhubproto/` stay free of radio and ESP-IDF dependencies, and host-testable (SPEC invariant 1).
- Fixed capacity, no allocation, in every core container.
- Every stored blob: magic + version + fixed-width records, loaded all-or-nothing; a corrupt blob is ignored, never fatal.
- Warnings are signal: `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion`, 2-space indent, `snake_case` files.
- Protocol/logic changes come with host unit tests.
- `ButtonEvent::Triple = 9`; gesture `Release` is never assignable.
- Synthesized `Double`/`Triple` require `bound_to == 0`; a *native* `Double`/`Hold` (present in `seen`) is unaffected.
- Direct binding and hub-side functions on native gestures exclude each other symmetrically.
- `Level` is bound to a target only when that target declares `brightness`.
- The remote's existing binding to the coordinator is never removed.

## Review Focus

Inputs the spec implies but no task's own happy-path tests exercise, most likely to bite first:

1. **The target device is gone** (unpaired, or the chip dropped it): a function points at an entity that no longer exists. Expected: the function is skipped, nothing crashes, and the button's tile comes back in the room grid. → test in Task 1 and Task 9.
2. **A press arrives before the registry is populated** (brain just rebooted, table loaded from NVS, entities not yet re-declared). Expected: no command is sent to a non-existent entity, and no stale desired state is written. → test in Task 7's host-level counterpart, Task 5.
3. **Two remotes target the same device.** Expected: the device sheet lists both, not the first. → test in Task 9.
4. **`Release` never arrives** (the remote went out of range mid-hold). Expected: the ramp stops at the 5 s safety limit. → test in Task 3.
5. **A stored blob from an older/corrupt build.** Expected: `load` returns false, the table stays empty, the hub boots. → test in Task 1.

---

### Task 1: `core/button_map.hpp` — the table

**Files:**
- Create: `core/include/core/button_map.hpp`
- Create: `core/test/test_button_map.cpp`
- Modify: `core/test/CMakeLists.txt` (add the test file to `core_tests`)
- Modify: `libhubproto/include/hubproto/attrs.hpp` (add `Triple = 9` to `ButtonEvent`)
- Modify: `SPEC.md:329` (the `event` row: add `9 triple`)

**Interfaces:**
- Consumes: `hubproto::attr::ButtonEvent`, `hubproto::Value`, `core::kSceneTarget` (from `core/scene_table.hpp`).
- Produces:
  ```cpp
  namespace core {
  enum class Gesture : std::uint8_t { On, Off, Press, Up, Down, Hold, Double, Triple };
  inline constexpr std::size_t kGestures = 8;

  // Gesture <-> the wire's ButtonEvent. Release has no gesture.
  bool gesture_of(hubproto::attr::ButtonEvent ev, Gesture& out) noexcept;
  hubproto::attr::ButtonEvent event_of(Gesture g) noexcept;
  bool is_native_gesture(Gesture g) noexcept;        // everything but Double/Triple
  std::uint16_t seen_bit(hubproto::attr::ButtonEvent ev) noexcept;

  enum class Op : std::uint8_t { None, Set, Toggle, DimUp, DimDown, Scene };

  template <std::size_t MaxButtons = 8>
  class ButtonMap {
   public:
    static constexpr std::uint16_t kMagic = 0x424D;  // 'BM'
    static constexpr std::uint8_t kVersion = 1;
    struct Binding { Op op = Op::None; std::uint16_t entity = 0; std::uint8_t attr = 0;
                     hubproto::Value value{}; };
    struct Button { bool active = false; std::uint16_t entity_id = 0; std::uint16_t seen = 0;
                    std::uint16_t bound_to = 0; Binding gestures[kGestures] = {}; };

    enum class Err : std::uint8_t { Ok, Full, NoButton, BoundExcludesSynth, BoundExcludesActions,
                                    ActionsExcludeBound };

    Err set(std::uint16_t button, Gesture g, const Binding& b) noexcept;
    Err bind(std::uint16_t button, std::uint16_t target) noexcept;
    void unbind(std::uint16_t button) noexcept;
    bool clear(std::uint16_t button, Gesture g) noexcept;
    bool forget(std::uint16_t button) noexcept;              // the button entity is gone
    bool note_seen(std::uint16_t button, hubproto::attr::ButtonEvent ev) noexcept;  // true if new
    const Button* find(std::uint16_t button) const noexcept;
    const Button* get(std::size_t slot) const noexcept;
    std::size_t active_count() const noexcept;
    // 0 when the button has no single target (none, or several different ones).
    std::uint16_t sole_target(std::uint16_t button) const noexcept;
    bool has_native_actions(std::uint16_t button) const noexcept;
    bool wants_synthesis(std::uint16_t button) const noexcept;  // Double or Triple configured
    std::size_t save(void* out, std::size_t cap) const noexcept;
    bool load(const void* in, std::size_t len) noexcept;
  };
  }  // namespace core
  ```

- [ ] **Step 1: Write the failing tests** in `core/test/test_button_map.cpp`

```cpp
TEST_CASE("a gesture round-trips through the wire's event code")       // every Gesture, and Release -> no gesture
TEST_CASE("a function is stored and read back per gesture")
TEST_CASE("the table fills up and says so")                            // MaxButtons + 1 -> Err::Full
TEST_CASE("a direct binding refuses a synthesized double")             // bind, then set(Double) -> BoundExcludesSynth
TEST_CASE("a direct binding allows a native double")                   // note_seen(Double) first, then set -> Ok
TEST_CASE("a direct binding refuses functions on native gestures")     // bind, then set(On) -> BoundExcludesActions
TEST_CASE("functions on native gestures refuse a direct binding")      // set(On), then bind -> ActionsExcludeBound
TEST_CASE("sole_target is the one device every function points at")    // same target twice -> that id
TEST_CASE("sole_target is zero when functions point at two devices")
TEST_CASE("sole_target is the bound device when the remote is bound")
TEST_CASE("seen remembers which codes the device actually sent")
TEST_CASE("the table survives save and load")
TEST_CASE("a corrupt blob is refused and leaves the table empty")      // bad magic, bad version, truncated, Review Focus 5
TEST_CASE("forget drops a button whose entity is gone")                // Review Focus 1
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `cmake -S . -B build && cmake --build build 2>&1 | tail -5`
Expected: FAIL — `core/button_map.hpp: No such file or directory`

- [ ] **Step 3: Add `Triple = 9` to `hubproto::attr::ButtonEvent` and the `event` row in `SPEC.md`**

- [ ] **Step 4: Implement `core/button_map.hpp` with the interface above**

Mirror `core/scene_table.hpp` for `save`/`load`: 6-byte header (magic u16, version u8, count u8, reserved u16), then fixed-width records. One record = `entity_id u16, seen u16, bound_to u16`, then `kGestures` bindings of `op u8, entity u16, attr u8, value(type u8, len u8, raw[4])` = 9 bytes, so 6 + 8×9 = 78 bytes per button and 630 bytes for 8 — within the NVS budget in the spec. `load` validates every record before touching the live table.

- [ ] **Step 5: Run the tests to verify they pass**

Run: `cmake --build build && ctest --test-dir build -R "button" --output-on-failure`
Expected: PASS, and the whole suite still green (`ctest --test-dir build`)

- [ ] **Step 6: Commit**

```bash
git add core/include/core/button_map.hpp core/test/test_button_map.cpp core/test/CMakeLists.txt libhubproto/include/hubproto/attrs.hpp SPEC.md
git commit -m "feat(core): ButtonMap — what each press of a remote does"
```

---

### Task 2: `core/press_counter.hpp` — double and triple press

**Files:**
- Create: `core/include/core/press_counter.hpp`
- Create: `core/test/test_press_counter.cpp`
- Modify: `core/test/CMakeLists.txt`

**Interfaces:**
- Consumes: `core::Gesture`, `hubproto::attr::ButtonEvent` (Task 1).
- Produces:
  ```cpp
  namespace core {
  inline constexpr std::uint32_t kMultiPressWindowMs = 400;  // == attr::kButtonEventMs

  class PressCounter {                       // one per button; the caller keeps them
   public:
    struct Out { bool fire = false; Gesture gesture = Gesture::Press; };
    // `synthesize`: does this button have Double or Triple configured
    // (ButtonMap::wants_synthesis)? False -> a press fires at once.
    Out on_event(hubproto::attr::ButtonEvent ev, bool synthesize, std::uint32_t now_ms) noexcept;
    Out on_tick(std::uint32_t now_ms) noexcept;   // fires the pending single/double when the window closes
    bool pending() const noexcept;
  };
  }  // namespace core
  ```

- [ ] **Step 1: Write the failing tests** in `core/test/test_press_counter.cpp`

```cpp
TEST_CASE("without a double configured a press fires at once")          // synthesize=false -> fire now, no pending
TEST_CASE("with a double configured a single press waits for the window")
TEST_CASE("a single press fires once the window closes")                // on_tick at +400 ms -> Gesture::Press
TEST_CASE("two presses inside the window make a double")
TEST_CASE("three presses inside the window make a triple")
TEST_CASE("the window restarts on the second press")                    // presses at 0 and 399 and 700 -> triple
TEST_CASE("a fourth press starts over")                                 // triple fires, then a new single
TEST_CASE("a press of the other button does not count toward the first")// On then Off -> two singles
TEST_CASE("a hold is not counted as a press")                           // Up/Down/Hold pass through untouched
```

- [ ] **Step 2: Run to verify they fail**

Run: `cmake --build build 2>&1 | tail -5`
Expected: FAIL — `core/press_counter.hpp: No such file or directory`

- [ ] **Step 3: Implement `core/press_counter.hpp`**

Only `On`, `Off` and `Press` are counted; every other code passes straight through with `fire = true`. Time is injected — no clock inside.

- [ ] **Step 4: Run to verify they pass**

Run: `ctest --test-dir build -R "press" --output-on-failure`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/press_counter.hpp core/test/test_press_counter.cpp core/test/CMakeLists.txt
git commit -m "feat(core): PressCounter — double and triple press, without slowing a single one"
```

---

### Task 3: `core/dim_ramp.hpp` — dim while held

**Files:**
- Create: `core/include/core/dim_ramp.hpp`
- Create: `core/test/test_dim_ramp.cpp`
- Modify: `core/test/CMakeLists.txt`

**Interfaces:**
- Produces:
  ```cpp
  namespace core {
  class DimRamp {
   public:
    static constexpr std::uint32_t kStepMs = 250;
    static constexpr std::uint8_t  kStep = 25;        // of 254, ~10 %
    static constexpr std::uint32_t kSafetyMs = 5000;  // a lost Release must not ramp forever
    struct Step { bool send = false; std::uint8_t level = 0; };

    void start(std::uint16_t entity, bool up, std::uint8_t from, std::uint32_t now_ms) noexcept;
    void stop() noexcept;
    Step tick(std::uint32_t now_ms) noexcept;
    bool running() const noexcept;
    std::uint16_t entity() const noexcept;
  };
  }  // namespace core
  ```

- [ ] **Step 1: Write the failing tests** in `core/test/test_dim_ramp.cpp`

```cpp
TEST_CASE("a ramp steps up every 250 ms")
TEST_CASE("a ramp down stops at the floor")                  // level 1, never 0: off is not a brightness
TEST_CASE("a ramp up stops at the ceiling")                  // 254
TEST_CASE("stop ends the ramp")
TEST_CASE("a lost release stops the ramp after five seconds")  // Review Focus 4
TEST_CASE("a ramp that is not running sends nothing")
```

- [ ] **Step 2: Run to verify they fail**

Run: `cmake --build build 2>&1 | tail -5`
Expected: FAIL — `core/dim_ramp.hpp: No such file or directory`

- [ ] **Step 3: Implement `core/dim_ramp.hpp`**

- [ ] **Step 4: Run to verify they pass**

Run: `ctest --test-dir build -R "ramp" --output-on-failure`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/dim_ramp.hpp core/test/test_dim_ramp.cpp core/test/CMakeLists.txt
git commit -m "feat(core): DimRamp — brightness steps while a button is held"
```

---

### Task 4: `MsgType::Bind` on the wire

**Files:**
- Modify: `libhubproto/include/hubproto/message.hpp` (add `Bind = 0x68` to `MsgType`; `is_known_type`)
- Modify: `libhubproto/include/hubproto/payload.hpp` (codec, next to `encode_identify`)
- Modify: `libhubproto/src/payload.cpp` (or wherever `encode_identify` is defined — follow it)
- Create: `libhubproto/test/test_payload_bind.cpp`
- Modify: `libhubproto/test/CMakeLists.txt`

**Interfaces:**
- Produces:
  ```cpp
  namespace hubproto {
  enum class BindOp : std::uint8_t { Bind = 0, Unbind = 1 };
  // Payload: op u8, target_entity u16 LE. The button is header.entity_id (as Identify does).
  inline constexpr std::size_t kBindSize = 3;
  EncodeResult encode_bind(BindOp op, std::uint16_t target, std::uint8_t* out, std::size_t cap) noexcept;
  bool decode_bind(const std::uint8_t* in, std::size_t len, BindOp& op, std::uint16_t& target) noexcept;
  }
  ```

- [ ] **Step 1: Write the failing tests** in `libhubproto/test/test_payload_bind.cpp`

```cpp
TEST_CASE("a bind request round-trips")
TEST_CASE("an unbind request round-trips")
TEST_CASE("a short buffer is refused by the decoder")
TEST_CASE("a small output buffer is refused by the encoder")
TEST_CASE("an unknown op byte is refused")
TEST_CASE("Bind is a known message type")        // is_known_type(0x68)
```

- [ ] **Step 2: Run to verify they fail**

Run: `cmake --build build 2>&1 | tail -5`
Expected: FAIL — `encode_bind` not declared

- [ ] **Step 3: Implement the codec and add `Bind = 0x68` to `MsgType` and `is_known_type`**

Comment it in the enum in the same voice as its neighbours: brain→chip, the button in the header, the target in the payload.

- [ ] **Step 4: Run to verify they pass**

Run: `ctest --test-dir build -R "bind" --output-on-failure`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add libhubproto/include/hubproto/message.hpp libhubproto/include/hubproto/payload.hpp libhubproto/src/payload.cpp libhubproto/test/test_payload_bind.cpp libhubproto/test/CMakeLists.txt
git commit -m "feat(hubproto): Bind (0x68) — tell the coordinator to bind a remote to a device"
```

---

### Task 5: App-protocol requests — `button.set` / `clear` / `bind` / `unbind`

**Files:**
- Modify: `core/include/core/app_requests.hpp`
- Modify: `core/test/test_app_requests.cpp`
- Modify: `docs/app-protocol.md` (§5, the op list)

**Interfaces:**
- Consumes: `ButtonMap` (Task 1), the existing `Outcome` / `Err` / `detail::get_int` helpers in this header, and the `scene` argument handling already used by `timer_add`.
- Produces:
  ```cpp
  namespace core::app {
  template <class Reg, class Map, class Scenes>
  Outcome button_set(const Reg& reg, Map& map, const Scenes& scenes, const Reader& r, int args);
  template <class Reg, class Map>
  Outcome button_clear(const Reg& reg, Map& map, const Reader& r, int args);
  template <class Reg, class Map>
  Outcome button_bind(const Reg& reg, Map& map, const Reader& r, int args);
  template <class Reg, class Map>
  Outcome button_unbind(const Reg& reg, Map& map, const Reader& r, int args);
  }
  ```

  `button.set` args: `entity` (a `device_type == Button` entity), `gesture` (one of the names in Task 9's `GESTURE_WIRE`), `op` (`none|set|toggle|dim_up|dim_down|scene`), plus `target` + `value` for `set`, `target` for `toggle`/`dim_up`/`dim_down`, `scene` for `scene`.
  `button.bind` args: `entity`, `target`.

- [ ] **Step 1: Write the failing tests** in `core/test/test_app_requests.cpp`

```cpp
TEST_CASE("button.set stores a function")
TEST_CASE("button.set refuses an entity that is not a button")
TEST_CASE("button.set refuses a gesture the device has never sent")        // not in `seen`, and not Double/Triple
TEST_CASE("button.set refuses a target that does not exist")               // Review Focus 1
TEST_CASE("button.set refuses dim on a target with no brightness")         // read_only
TEST_CASE("button.set refuses a value outside the attribute's range")
TEST_CASE("button.set refuses a double while the remote is bound")         // with the spec's wording
TEST_CASE("button.bind refuses a target with no on/off")
TEST_CASE("button.bind refuses while native gestures carry functions")
TEST_CASE("button.bind accepts and records the target")
TEST_CASE("button.clear removes one gesture and leaves the others")
TEST_CASE("button.unbind clears the binding")
TEST_CASE("a function whose target vanished is reported, not sent")        // Review Focus 2: resolve against an empty registry
```

- [ ] **Step 2: Run to verify they fail**

Run: `cmake --build build 2>&1 | tail -5`
Expected: FAIL — `button_set` not declared

- [ ] **Step 3: Implement the four functions in `core/include/core/app_requests.hpp`**

Reuse `detail::on_off_target` for `toggle`, and the existing scene-name resolution (`kSceneTarget` + scene id) for `scene`. Map `ButtonMap::Err` onto `Err::BadArgs` / `Err::TableFull`, each with the wording from the spec so the app can show it verbatim.

- [ ] **Step 4: Run to verify they pass**

Run: `ctest --test-dir build -R "button" --output-on-failure`
Expected: PASS

- [ ] **Step 5: Document the four ops in `docs/app-protocol.md` §5 and commit**

```bash
git add core/include/core/app_requests.hpp core/test/test_app_requests.cpp docs/app-protocol.md
git commit -m "feat(core): button.set/clear/bind/unbind over the app protocol"
```

---

### Task 6: Snapshot section `buttons`

**Files:**
- Modify: `core/include/core/app_protocol.hpp` (`Section`, `kSections`, `section_key`, `write_button`)
- Modify: `core/test/test_app_protocol.cpp`
- Modify: `docs/app-protocol.md` (the snapshot section list)

**Interfaces:**
- Consumes: `ButtonMap::Button` (Task 1), the existing `JsonWriter` and `write_scene` style.
- Produces:
  ```cpp
  namespace core::app {
  enum class Section : std::uint8_t { Entities, Chips, Rules, Schedules, Timers, Scenes, Buttons };
  inline constexpr int kSections = 7;
  // {"entity":256,"seen":["on","off","up","down"],"bound_to":257,"bind_pending":false,
  //  "gestures":[{"gesture":"on","op":"toggle","target":257}, …]}
  template <class Button>
  void write_button(JsonWriter& w, const Button& b, bool bind_pending,
                    const char* (*scene_name)(std::uint8_t));
  }
  ```
  `Button` is `core::ButtonMap<N>::Button` — templated, because this header does not
  depend on a particular capacity (the same way it stays free of the registry's).
  `scene_name` is the resolver the brain already passes for rules and timers; follow that
  signature exactly as it exists in this header. `bind_pending` is **runtime-only** state
  (there is no such field in the table): the brain sets it when it sends `Bind` and clears
  it on the `CmdAck`, so a reader has to be told it rather than read it off the button.

- [ ] **Step 1: Write the failing tests** in `core/test/test_app_protocol.cpp`

```cpp
TEST_CASE("a button is written with its seen codes and its functions")
TEST_CASE("a scene function is written by name, not by id")
TEST_CASE("a bound button carries bound_to and no gesture functions")
TEST_CASE("the snapshot has a buttons section")          // section_key(Section::Buttons) == "buttons"
TEST_CASE("the snapshot splits parts with buttons in them")
```

- [ ] **Step 2: Run to verify they fail**

Run: `cmake --build build 2>&1 | tail -5`
Expected: FAIL — `Section::Buttons` not a member

- [ ] **Step 3: Add the section and implement `write_button`**

- [ ] **Step 4: Run to verify they pass**

Run: `ctest --test-dir build -R "snapshot|button" --output-on-failure`
Expected: PASS, and the full suite green

- [ ] **Step 5: Commit**

```bash
git add core/include/core/app_protocol.hpp core/test/test_app_protocol.cpp docs/app-protocol.md
git commit -m "feat(core): buttons in the snapshot"
```

---

### Task 7: The brain wires it together

No host tests of its own: every testable decision was extracted into Tasks 1–6. This task is integration, and it is proved by the build plus Task 11's hardware run.

**Files:**
- Modify: `firmware/brain-s3/main/main.cpp`
- Modify: `core/include/core/event_log.hpp` (`CmdSource::Button = 9`, `kCmdSourceMax` 8 → 9)
- Modify: `app/src/model/history.ts` (the matching source word — keep the two ends in step)

**Interfaces:**
- Consumes: everything from Tasks 1–6, plus the brain's own `persist_*`/`restore_*` pattern (`main.cpp:1529`), `run_action` (`main.cpp:2130`), `CmdSrcScope` (`main.cpp:572`), the snapshot `Source` (`main.cpp:3414`) and `on_bus_forward`.

- [ ] **Step 1: Add `CmdSource::Button = 9`, bump `kCmdSourceMax`, and add its word in `history.ts`**

- [ ] **Step 2: Hold the table and persist it**

`using Buttons = core::ButtonMap<8>;` plus `g_buttons`, `persist_buttons` / `restore_buttons` on NVS key `buttons`, copied from `persist_scenes` / `restore_scenes` (`main.cpp:1529-1556`).

- [ ] **Step 3: Handle an incoming `STATE(event=…)` from a button entity**

In the brain's inbound path: `note_seen`, then feed `PressCounter` (one per button, `wants_synthesis` decides the delay), then run the resolved gesture's function through `run_action` under `CmdSrcScope src(core::CmdSource::Button)`. A synthesized gesture is re-published on the bus with `ChipRouter::inject_inbound()` and the owning chip's **current** `boot_id` (`RadioCoordinator::boot_id_of()`) — `publish()` would be dropped, as the spec says. The counter's `on_tick` runs in the main loop. When `bound_to != 0`, no function runs: the device already acted.

- [ ] **Step 4: Run the dim ramp in the main loop**

`DimRamp` per held button: `Up`/`Down` starts it from the target's current brightness, `Release` stops it, each `Step` goes out through `Dispatcher::send`.

- [ ] **Step 5: Dispatch the four ops and answer the snapshot**

Add `button.set/clear/bind/unbind` beside `scene.put` (`main.cpp:4034`); `button.bind`/`unbind` also send `MsgType::Bind` to the Zigbee chip. Add `Section::Buttons` to the snapshot `Source` (count + write, following `Section::Scenes` at `main.cpp:3451` and `:3481`). Keep `bind_pending` as a runtime set of button ids: a button goes in when `Bind` is sent and comes out on the `CmdAck`, and that is what `write_button` is handed. Any change forces the structural resync the other tables already trigger.

- [ ] **Step 6: Forget a button whose entity is gone, and re-arm a binding after a re-pair**

On `UNDECLARE` / registry removal: `forget()` the button and persist. If a button comes back with `bound_to` set, queue the bind again (Task 8 delivers it).

- [ ] **Step 7: Console command `button`**

`button` (list), `button <id_or_name> <gesture> <function…>`, `button <id_or_name> bind <target>`, `button <id_or_name> unbind` — same argument style as `rule` and `scene`, and sharing the validators from Task 5 so the console cannot be laxer than the app.

- [ ] **Step 8: Build**

Run: `cd firmware/brain-s3 && pio run` (and `scripts/matter-build.sh brain-s3` if the Matter image is the one to flash)
Expected: 0 errors, 0 warnings; the image still fits its slot (`scripts/partition-table.py`)

- [ ] **Step 9: Commit**

```bash
git add firmware/brain-s3/main/main.cpp core/include/core/event_log.hpp app/src/model/history.ts
git commit -m "feat(brain-s3): run button functions, synthesize double/triple, dim while held"
```

---

### Task 8: The coordinator binds a remote to a device

**Files:**
- Modify: `firmware/zigbee-c6/main/main.cpp`

**Interfaces:**
- Consumes: `hubproto::decode_bind` (Task 4), the chip's `ZbEntity` table, `find_by_addr`, `bind_cluster` (`main.cpp:991`), `raw_command_cb` (`main.cpp:1685`), `setup_reporting` (`main.cpp:1097`).
- Produces: a `CmdAck` echoing the request's `seq`.

- [ ] **Step 1: Generalise `bind_cluster` to take a destination**

Today it always binds to the coordinator (`main.cpp:999-1002`). Give it a destination (IEEE + endpoint) defaulting to the coordinator, so every existing call keeps its behaviour.

- [ ] **Step 2: Handle `MsgType::Bind` in `on_bus_message`**

Beside `case hubproto::MsgType::Command` (`main.cpp:966`). Resolve the button from `header.entity_id` and the target from the payload; refuse with `CmdAck` Unreachable when either is unknown. Choose clusters by the target's caps: `On/Off` when it has `kCapOnOff`, `Level` **only** when it has `kCapDimming`. Never touch the coordinator binding.

- [ ] **Step 3: Queue the request until the remote is awake**

A battery remote listens only right after it transmits, so a `Bind_req` sent at an arbitrary moment is lost. Keep one pending request per button; flush it from `raw_command_cb` (the remote has just spoken, so it is awake); give up after 2 minutes and answer `CmdAck` Unreachable. Log both the queueing and the flush — "sent" and "queued" must be distinguishable in the log.

- [ ] **Step 4: Build**

Run: `cd firmware/zigbee-c6 && rm -f sdkconfig && idf.py set-target esp32c6 && idf.py build`
Expected: 0 errors; free space in the app slot reported

- [ ] **Step 5: Commit**

```bash
git add firmware/zigbee-c6/main/main.cpp
git commit -m "feat(zigbee-c6): bind a remote straight to a device, queued until it wakes"
```

---

### Task 9: App model — `buttons.ts`

**Files:**
- Create: `app/src/model/buttons.ts`
- Create: `app/test/buttons.test.ts`
- Modify: `app/src/protocol/messages.ts` (the `Button` snapshot type)
- Modify: `app/src/protocol/cache.ts` (keep buttons across a restart, as rooms and names are kept)
- Modify: `app/src/model/grid.ts` (a button with a sole target leaves the room grid)
- Modify: `app/tools/mock-hub/hub.ts` (the four ops + a `buttons` section)

**Interfaces:**
- Produces:
  ```ts
  export type GestureName = 'on' | 'off' | 'press' | 'up' | 'down' | 'hold' | 'double' | 'triple';
  export type ButtonOp = 'none' | 'set' | 'toggle' | 'dim_up' | 'dim_down' | 'scene';

  /** One function, as it travels and as it is stored. */
  export interface ButtonFunction {
    op: ButtonOp;
    target?: number;        // the device, for every op but 'scene' and 'none'
    value?: Value;          // for 'set'
    scene?: string;         // for 'scene'
  }
  export interface ButtonGesture extends ButtonFunction { gesture: GestureName }
  export interface Button {
    entity: number;
    seen: GestureName[];
    bound_to: number | null;
    bind_pending: boolean;
    gestures: ButtonGesture[];
  }
  /** The args object for a `req` — what `HubClient.req(op, args)` takes. */
  export type ReqArgs = Record<string, unknown>;

  export function gestureText(g: GestureName): string;        // "the top button", "the top button, held" …
  export function gestureRows(b: Button): GestureName[];      // seen natives, plus double/triple per press code
  export function functionsFor(target: Entity | null, g: GestureName, scenes: Scene[]): ButtonFunction[];
  export function functionText(f: ButtonFunction, entities: Entity[], scenes: Scene[]): string;
  export function buttonRequest(b: Button, g: GestureName, f: ButtonFunction): ReqArgs;  // -> button.set args
  export function bindRequest(button: number, target: number): ReqArgs;
  export function buttonsFor(entity: number, buttons: Button[]): Button[];            // every remote on a device
  export function soleTarget(b: Button): number | null;
  ```

- [ ] **Step 1: Write the failing tests** in `app/test/buttons.test.ts`

```ts
it('reads On and Up as the top button, pressed and held')
it('offers double and triple next to a press code the device has sent')
it('offers no double while the remote is bound directly')
it('offers dim-while-held only on a dimmable target')
it('offers a scene only when the hub has one')
it('words a function with the device name')
it('builds button.set args in wire form')
it('lists every remote that targets one device')            // Review Focus 3
it('drops a function whose device is gone')                 // Review Focus 1
it('keeps a button out of the room grid once it has a sole target')
it('puts a button back in the grid when its target is gone') // Review Focus 1
```

- [ ] **Step 2: Run to verify they fail**

Run: `cd app && npx vitest run test/buttons.test.ts`
Expected: FAIL — cannot resolve `../src/model/buttons`

- [ ] **Step 3: Implement `app/src/model/buttons.ts`, the snapshot type, the cache field, the grid filter and the mock hub ops**

The gesture wording is this file's job, not the firmware's: `on`+`up` read as the top button, `off`+`down` as the bottom one, a lone `press` as "the button".

- [ ] **Step 4: Run to verify they pass**

Run: `cd app && npx vitest run test/buttons.test.ts && npx tsc --noEmit`
Expected: PASS; `tsc` clean but for the pre-existing `expo-camera` error

- [ ] **Step 5: Commit**

```bash
git add app/src/model/buttons.ts app/test/buttons.test.ts app/src/protocol/messages.ts app/src/protocol/cache.ts app/src/model/grid.ts app/tools/mock-hub/hub.ts
git commit -m "feat(app): the button model — gestures, the function catalog, requests"
```

---

### Task 10: App screens — setting a button up, and seeing it pressed

**Files:**
- Create: `app/src/ui/ButtonSetupScreen.tsx`
- Create: `app/test/ui-buttons.test.tsx`
- Modify: `app/src/ui/FindDevicesScreen.tsx` (offer "Set this button up" when a button joins)
- Modify: `app/src/ui/DeviceSheet.tsx` (the "Controlled by …" row → the button screen)
- Modify: `app/src/ui/DevicesScreen.tsx` (a long press on a button tile opens the setup screen)
- Modify: `app/src/hooks/useEntityActivity.ts` (surface the press for the toast and the flash)

**Interfaces:**
- Consumes: Task 9's model, `useHubClient`'s `req`, the live `state` push the hub already sends for `event`.

- [ ] **Step 1: Write the failing tests** in `app/test/ui-buttons.test.tsx`

```tsx
it('asks the person to press a key and shows nothing until one arrives')
it('adds a row the moment a gesture arrives')
it('highlights the row on every later press of the same key')     // this is what identifies the key
it('saves a chosen function with button.set')
it('explains that a direct binding rules out a double press')
it('says hold does nothing on a target that cannot dim')
it('asks for a key press to finish a binding and closes the step on the ack')
it('shows the controlling remote in the target device sheet')
it('toasts the resolved gesture once, not twice, on a double press')
```

- [ ] **Step 2: Run to verify they fail**

Run: `cd app && npx vitest run test/ui-buttons.test.tsx`
Expected: FAIL — cannot resolve `../src/ui/ButtonSetupScreen`

- [ ] **Step 3: Build the screen and the three entry points**

Follow the existing visual language (`ScreenHeader`, `Sheet`, `controls.tsx` button variants, `Theme.cardRadius`) — the layout itself is left to the builder per the spec §8.

- [ ] **Step 4: Run to verify they pass**

Run: `cd app && npx vitest run && npx tsc --noEmit`
Expected: PASS (whole suite), `tsc` clean but for the pre-existing `expo-camera` error

- [ ] **Step 5: Check it in a browser against the mock hub**

Run: `cd app && npm run mock-hub` and `npx expo export --platform web`, then drive the setup screen in a browser.
Expected: a row appears on each simulated gesture; the toast names the key

- [ ] **Step 6: Commit**

```bash
git add app/src/ui/ButtonSetupScreen.tsx app/test/ui-buttons.test.tsx app/src/ui/FindDevicesScreen.tsx app/src/ui/DeviceSheet.tsx app/src/ui/DevicesScreen.tsx app/src/hooks/useEntityActivity.ts
git commit -m "feat(app): set a button up, and see which key was pressed"
```

---

### Task 11: On the hardware (RODRET + INSPELNING)

The task is not done until this passes. Flash with `scripts/flash-all.sh` (it refuses to write the wrong image to a board, and does not erase NVS, so the Zigbee network survives).

- [ ] **Step 1: Flash and join**

Run: `scripts/flash-all.sh`, then `pair 180` on the brain console and join the RODRET.
Expected: it declares as `device_type=button`; `home` lists it

- [ ] **Step 2: Identify the keys**

Press each key and hold each key with the app open.
Expected: rows appear for the top and bottom keys, press and hold; each press highlights its row. Record which `ButtonEvent` codes actually arrive.

- [ ] **Step 3: Functions**

Assign "toggle the plug" to the top key; check the plug switches. Assign dim-while-held to a dimmable target if one is on the network; otherwise record that the hold-does-nothing wording is what shows.
Expected: the relay follows, and the history row says the command came from the button

- [ ] **Step 4: Double and triple**

Configure a double press, then check by hand that a single press does **not** feel delayed, and that a double and a triple fire their own functions.

- [ ] **Step 5: Direct binding, and the hub with the power off**

Bind the remote to the plug, finish the step with a key press, then **power the brain down** and press the key.
Expected: the plug switches with the hub off. With the hub back up, record honestly whether the coordinator still sees the presses (spec §4.3) — either answer is a result, not a failure.

- [ ] **Step 6: It survives a reboot**

Reboot the brain and the Zigbee chip.
Expected: the table, the functions and the binding are all still there

- [ ] **Step 7: Write down what happened**

Add a Status entry to `CLAUDE.md` in the project's voice — what was verified on hardware and what was not — and update `docs/zigbee-backlog.md` §1 (Generic Switch) and the task in the kanban.

- [ ] **Step 8: Commit**

```bash
git add CLAUDE.md docs/zigbee-backlog.md
git commit -m "docs: buttons verified on RODRET"
```
