# Automations rework — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Автоматизация получает список действий (у каждого своя задержка), имя, идентификатор и выключатель; её можно править; подсказки открывают редактор заполненным по этому дому.

**Architecture:** Действие становится отдельным портативным типом (`core/action_list.hpp`); семантика «сейчас или потом» живёт в одном месте (`core/action_runner.hpp`), а `RuleEngine`, `ScheduleTable` и таблица таймеров только зовут его. Отложенные действия хранятся строками таблицы таймеров с владельцем. Снаружи три таблицы сливаются в одно семейство вызовов `automation.*` со сквозной нумерацией — таблицу выбирает хаб.

**Tech Stack:** C++17 (portable `core/`, doctest + ctest), ESP-IDF 5.5 (brain-s3), TypeScript + React Native/Expo (app, vitest).

**Spec:** [docs/superpowers/specs/2026-12-24-automations-rework-design.md](../specs/2026-12-24-automations-rework-design.md)

## Global Constraints

- `core/` остаётся портативным C++17: никаких зависимостей от радио, ESP-IDF и аллокаций. Инварианты SPEC §3 не нарушаются.
- Каждая правка протокола и логики едет с хост-тестами (`ctest`); «проверено на железе» не заменяет тест.
- Предупреждения компилятора — сигнал: `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion`.
- Блобы NVS: `rules`, `schedules`, `timers` → версия 3; загрузчики v1 и v2 **остаются рабочими**.
- `Action.delay_s` — `u32`, секунды, максимум 604 800 (7 суток).
- До 8 действий в автоматизации (`kMaxActions = 8`); таблица отложенных действий — 32 строки.
- Идентификаторы автоматизаций — `u8`, 1..255, **сквозные на все три таблицы**; 0 означает «нет».
- Имя автоматизации — правило `core::valid_entity_name` (до 15 кодовых точек, до 30 байт), буфер 31 байт.
- Тексты в приложении — по-английски, как весь остальной клиент.
- Числа тестов в `docs/overview.md` сверяет CI: после работы прогнать `scripts/test-counts.sh --write`.

## Review Focus

Пять мест, которые спецификация подразумевает, но ни одна задача не проверяла бы сама по себе. Тест на каждое добавлен в задачу, которой принадлежит код.

1. **Блоб с работающего хаба (v2) читается новой прошивкой** — ничего не потеряно, ids выданы, `enabled = true`, у таймера прежняя задержка стала `after`. Потеря здесь = стёртый дом. → задачи 3, 4, 5.
2. **Отложенное действие ждёт, а его цель исчезла** (устройство отвязали, сцену или группу удалили) — действие не отправляется и пишет отказ, а не уходит в несуществующую сущность. → задача 6.
3. **Таблица отложенных действий полна** (32) в момент срабатывания — действие не теряется молча: отказ в журнале. → задача 6.
4. **Отложенное действие переживает перезагрузку** — в блобе остаток, а не абсолютный момент; просроченное больше `kDefaultMaxOverdueSeconds` отбрасывается. → задача 5.
5. **Автоматизацию выключили или удалили, пока её действие висело** — висящее снимается, выключенная не срабатывает. → задачи 6, 7.

---

## File Structure

**Создаются**

| Файл | За что отвечает |
|---|---|
| `core/include/core/action_list.hpp` | `Action`, `ActionList`, кодек одного действия (13 байт). |
| `core/include/core/automation_id.hpp` | `IdSpace` — сквозная выдача номеров. |
| `core/include/core/action_runner.hpp` | Семантика §4.2: что отправить сейчас, что отложить, что снять. |
| `core/test/test_action_list.cpp`, `test_automation_id.cpp`, `test_action_runner.cpp` | Их тесты. |
| `app/src/ui/AutomationTimeline.tsx` | Лента времени: группы действий по задержке. |
| `app/src/model/recipes.ts` | Рецепты с резолверами (заменяют `PRESET_AUTOMATIONS` и `suggestions.ts`). |
| `app/test/recipes.test.ts`, `app/test/ui-automation-edit.test.tsx` | Их тесты. |

**Меняются**

| Файл | Что в нём меняется |
|---|---|
| `core/include/core/rule_engine.hpp` | `Rule` несёт `id`/`name`/`enabled`/`ActionList`; блоб v3; `evaluate` отдаёт список бегунку. |
| `core/include/core/schedule_table.hpp` | То же для `Schedule`; блоб v3. |
| `core/include/core/timer_table.hpp` | Строка = отложенное действие с владельцем; 32 слота; `cancel_owner`; блоб v3. |
| `core/include/core/app_requests.hpp` | `automation_add/set/del/enable` вместо шести прежних. |
| `core/include/core/app_protocol.hpp` | `write_automation`, раздел снимка `Automations` вместо трёх. |
| `firmware/brain-s3/main/main.cpp` | Хранение, бегунок на главном цикле, отпечаток, консоль, история. |
| `app/src/model/automation.ts` | Черновик со списком действий, именем, `after`; один вызов. |
| `app/src/ui/AutomationBuilder.tsx`, `AutomationsScreen.tsx`, `AutomationEditor.tsx` | Лента, карточки, режим правки. |
| `app/src/ui/NewAutomation.tsx`, `AutomationChooser.tsx`, `Suggestions.tsx` | Сливаются в один экран рецептов. |
| `app/tools/hub-check.ts`, `docs/app-protocol.md`, `docs/automations.md` | Новые имена вызовов и форма снимка. |
| `CLAUDE.md` | Запись в § Status по итогам. |

**Удаляются:** `PRESET_AUTOMATIONS` (из `model/automation.ts`), `app/src/model/suggestions.ts`.

---

### Task 1: Действие как тип

**Files:**
- Create: `core/include/core/action_list.hpp`
- Create: `core/test/test_action_list.cpp`
- Modify: `core/test/CMakeLists.txt`

**Interfaces:**
- Consumes: `hubproto::Value` (`libhubproto/include/hubproto/payload.hpp`), `core::kSceneTarget` (`scene_table.hpp`), `core::kGroupTarget` (`group_table.hpp`).
- Produces:
  ```cpp
  namespace core {
  inline constexpr std::size_t kMaxActions = 8;
  inline constexpr std::size_t kActionWireSize = 13;
  inline constexpr std::uint32_t kMaxActionDelayS = 7u * 24 * 3600;

  struct Action {
    std::uint16_t   entity = 0;   // устройство, либо kSceneTarget, либо kGroupTarget
    std::uint8_t    attr = 0;     // атрибут; для сцены — её id; для группы — id группы
    hubproto::Value value{};
    std::uint32_t   delay_s = 0;  // 0 = сразу
  };
  struct ActionList {
    std::uint8_t count = 0;
    Action items[kMaxActions]{};
    bool add(const Action& a) noexcept;      // false, если список полон
  };
  void put_action(std::uint8_t* p, const Action& a) noexcept;   // пишет kActionWireSize байт
  bool get_action(const std::uint8_t* p, Action& out) noexcept; // false: чужой тип значения или delay_s > kMaxActionDelayS
  std::size_t action_list_wire_size(const ActionList& l) noexcept; // 1 + count * kActionWireSize
  }
  ```

- [ ] **Step 1: Write the failing tests** in `core/test/test_action_list.cpp`

```cpp
TEST_CASE("an action survives a round trip through its wire form") {
  core::Action a{};
  a.entity = 0x0100; a.attr = 0x01;
  a.value = hubproto::Value::make_bool(false);
  a.delay_s = 1800;
  std::uint8_t buf[core::kActionWireSize];
  core::put_action(buf, a);
  core::Action back{};
  CHECK(core::get_action(buf, back));
  CHECK(back.entity == 0x0100);
  CHECK(back.attr == 0x01);
  CHECK(back.delay_s == 1800);
  CHECK(back.value == a.value);
}

TEST_CASE("a delay longer than seven days is refused") {
  core::Action a{};
  a.value = hubproto::Value::make_bool(true);
  a.delay_s = core::kMaxActionDelayS + 1;
  std::uint8_t buf[core::kActionWireSize];
  core::put_action(buf, a);
  core::Action back{};
  CHECK_FALSE(core::get_action(buf, back));
}

TEST_CASE("an unknown value type is refused") {
  std::uint8_t buf[core::kActionWireSize] = {};
  buf[3] = 0xEE;  // value type
  core::Action back{};
  CHECK_FALSE(core::get_action(buf, back));
}

TEST_CASE("a list takes eight actions and no more") {
  core::ActionList l{};
  core::Action a{}; a.value = hubproto::Value::make_bool(true);
  for (std::size_t i = 0; i < core::kMaxActions; ++i) CHECK(l.add(a));
  CHECK_FALSE(l.add(a));
  CHECK(l.count == core::kMaxActions);
  CHECK(core::action_list_wire_size(l) == 1 + core::kMaxActions * core::kActionWireSize);
}
```

- [ ] **Step 2: Run them to verify they fail**

Run: `cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure -R action_list`
Expected: FAIL — файла нет, сборка не проходит.

- [ ] **Step 3: Implement `core/include/core/action_list.hpp`**

Раскладка на проводе: `entity u16 LE | attr u8 | value (type u8, len u8, raw[4]) | delay_s u32 LE`. Проверку типа значения взять такой же, как `get_value` в `rule_engine.hpp` (`hubproto::value_size(t) != 0 && len == value_size(t)`) — это уже принятая в проекте строгость.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure -R action_list`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/action_list.hpp core/test/test_action_list.cpp core/test/CMakeLists.txt
git commit -m "core: an automation action is a type of its own, with its own delay"
```

---

### Task 2: Сквозная нумерация

**Files:**
- Create: `core/include/core/automation_id.hpp`
- Create: `core/test/test_automation_id.cpp`
- Modify: `core/test/CMakeLists.txt`

**Interfaces:**
- Produces:
  ```cpp
  namespace core {
  // Номера автоматизаций общие на три таблицы: «правило 7» и «расписание 7» не сосуществуют.
  class IdSpace {
   public:
    using InUseFn = bool (*)(void* ctx, std::uint8_t id);
    void observe(std::uint8_t id) noexcept;        // номер, прочитанный из блоба
    std::uint8_t last() const noexcept;            // счётчик, который пишется в заголовок блоба
    void set_last(std::uint8_t v) noexcept;        // счётчик, прочитанный из заголовка
    std::uint8_t alloc(InUseFn in_use, void* ctx) noexcept;  // 0 = свободных нет
  };
  }
  ```

- [ ] **Step 1: Write the failing tests** in `core/test/test_automation_id.cpp`

```cpp
TEST_CASE("a fresh space hands out 1, 2, 3") {
  core::IdSpace s;
  auto none = [](void*, std::uint8_t) { return false; };
  CHECK(s.alloc(none, nullptr) == 1);
  CHECK(s.alloc(none, nullptr) == 2);
  CHECK(s.alloc(none, nullptr) == 3);
}

TEST_CASE("deleting the last automation does not hand its number to the next one") {
  core::IdSpace s;
  auto none = [](void*, std::uint8_t) { return false; };
  CHECK(s.alloc(none, nullptr) == 1);
  CHECK(s.alloc(none, nullptr) == 2);   // затем автоматизацию 2 удалили
  CHECK(s.alloc(none, nullptr) == 3);
}

TEST_CASE("the counter is restored from a blob header and continues") {
  core::IdSpace s;
  s.set_last(40);
  s.observe(41);                        // номер, встреченный в записи
  auto none = [](void*, std::uint8_t) { return false; };
  CHECK(s.alloc(none, nullptr) == 42);
}

TEST_CASE("after a wrap it skips the numbers still in use") {
  core::IdSpace s;
  s.set_last(254);
  auto taken_one = [](void*, std::uint8_t id) { return id == 1; };
  CHECK(s.alloc(taken_one, nullptr) == 255);
  CHECK(s.alloc(taken_one, nullptr) == 2);   // 1 занят, 0 не выдаётся
}

TEST_CASE("a full space says so") {
  core::IdSpace s;
  auto all = [](void*, std::uint8_t) { return true; };
  CHECK(s.alloc(all, nullptr) == 0);
}
```

- [ ] **Step 2: Run them to verify they fail**

Run: `ctest --test-dir build --output-on-failure -R automation_id`
Expected: FAIL

- [ ] **Step 3: Implement `core/include/core/automation_id.hpp`**

`alloc` идёт от `last_ + 1`, перескакивая 0 и занятые номера, и сдаётся, обойдя 255 кандидатов.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure -R automation_id`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/automation_id.hpp core/test/test_automation_id.cpp core/test/CMakeLists.txt
git commit -m "core: one id space for all three kinds of automation"
```

---

### Task 3: Правило — список действий, имя, номер, выключатель

**Files:**
- Modify: `core/include/core/rule_engine.hpp`
- Modify: `core/test/test_rule_engine.cpp`, `core/test/test_rule_conditions.cpp`
- Test: `core/test/test_rule_engine.cpp`

**Interfaces:**
- Consumes: `core::ActionList`, `core::put_action` / `get_action` (задача 1).
- Produces:
  ```cpp
  struct Rule {
    std::uint8_t    id = 0;
    char            name[31] = {};
    bool            enabled = true;
    std::uint16_t   trigger_entity; std::uint8_t trigger_attr;
    Predicate       match; CmpOp op; hubproto::Value operand;
    ActionList      actions;        // заменяет action_entity / action_attr / action_value
    // окно, кулдаун, доп. условие — без изменений
  };
  // Отдаёт весь список наружу вместо того, чтобы слать одно действие.
  using ActionsFn = void (*)(void* ctx, const Rule& rule, const ActionList& l, std::uint32_t now);
  void set_actions_hook(ActionsFn fn, void* ctx) noexcept;
  static constexpr std::uint8_t kVersion = 3;
  std::uint8_t id_counter() const noexcept;        // в заголовок блоба
  void set_id_counter(std::uint8_t v) noexcept;
  const Rule* find_by_id(std::uint8_t id) const noexcept;
  bool replace_by_id(std::uint8_t id, const Rule& r) noexcept;   // правка на месте; кулдаун сохраняется
  bool remove_by_id(std::uint8_t id) noexcept;
  ```
  Старый `set_action_hook` (одно действие, сцена) **удаляется**: его работу делает `ActionsFn`.

- [ ] **Step 1: Write the failing tests** in `core/test/test_rule_engine.cpp`

```cpp
TEST_CASE("a rule fires its whole list of actions") {
  // правило с тремя действиями: hook получает список из трёх, в порядке записи
}

TEST_CASE("a disabled rule does not fire") {
  // enabled = false; триггер приходит; hook не вызван
}

TEST_CASE("a v2 blob loads: one action, no delay, enabled, with a fresh id") {
  // байты v2-записи (36 байт, kEntryWireSize прежней версии) собираются руками
  CHECK(e.load(v2, sizeof(v2)));
  const core::Rule* r = e.rule_at(0);
  CHECK(r->actions.count == 1);
  CHECK(r->actions.items[0].delay_s == 0);
  CHECK(r->enabled);
  CHECK(r->id != 0);
  CHECK(r->name[0] == '\0');
}

TEST_CASE("a v3 blob survives a round trip with two actions and a name") {
  // save -> load, сверить имя, enabled, id, оба действия с их delay_s
}

TEST_CASE("entries are variable length: a one-action rule is shorter than an eight-action one") {
  CHECK(small.serialized_size() < big.serialized_size());
}

TEST_CASE("replace_by_id keeps the cool-down bookkeeping of the slot") {
  // правило с cooldown сработало; replace_by_id; сразу новый триггер — не срабатывает
}
```

- [ ] **Step 2: Run them to verify they fail**

Run: `ctest --test-dir build --output-on-failure -R rule`
Expected: FAIL

- [ ] **Step 3: Implement in `core/include/core/rule_engine.hpp`**

Запись v3: прежняя часть до действия, затем `id u8 | enabled u8 | name[31] | count u8 | count × 13`. Шаг по буферу — **переменный**, считается из `count` (NVS на хабе тесный, §4.5 спецификации); `serialized_size()` суммирует записи. Загрузчики v1/v2 читают прежние фиксированные записи и сворачивают единственное действие в список с `delay_s = 0`, `enabled = true`, пустым именем и номером из `IdSpace`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure`
Expected: PASS (включая прежние тесты правил — они правятся под новую форму `Rule`)

- [ ] **Step 5: Commit**

```bash
git add core/include/core/rule_engine.hpp core/test/test_rule_engine.cpp core/test/test_rule_conditions.cpp
git commit -m "core: a rule carries a list of actions, a name, an id and a switch"
```

---

### Task 4: Расписание — то же самое

**Files:**
- Modify: `core/include/core/schedule_table.hpp`
- Test: `core/test/test_schedule_table.cpp`

**Interfaces:**
- Consumes: `core::ActionList`, `core::IdSpace`.
- Produces: `Schedule` с полями `id`, `name[31]`, `enabled`, `ActionList actions` вместо `entity_id`/`attr_id`/`value`; `kVersion = 3`; `add_point(const ActionList&, point, weekdays, once_day)`; `find_by_id`, `replace_by_id`, `remove_by_id`, `id_counter()`, `set_id_counter()`. `FireCallback` отдаёт `const Schedule&`, как сейчас.

- [ ] **Step 1: Write the failing tests** in `core/test/test_schedule_table.cpp`

```cpp
TEST_CASE("a schedule fires its whole list of actions")
TEST_CASE("a disabled schedule does not fire")
TEST_CASE("a v2 blob loads: one action, enabled, a fresh id, last_fired_day kept")
TEST_CASE("replace_by_id keeps last_fired_day, so an edit at 22:05 does not fire 22:00 again") {
  // сработало сегодня; replace_by_id; poll в том же окне опоздания — не срабатывает
}
TEST_CASE("replace_by_id refuses a one-off whose date has gone by") {
  // once_day в прошлом при известном today — отказ, как в add
}
```

- [ ] **Step 2: Run them to verify they fail**

Run: `ctest --test-dir build --output-on-failure -R schedule`
Expected: FAIL

- [ ] **Step 3: Implement in `core/include/core/schedule_table.hpp`**

Запись v3: `minute u16 | weekdays u8 | last_fired_day i32 | once_day i32 | id u8 | enabled u8 | name[31] | count u8 | count × 13`, длина переменная. v1/v2 читаются как прежде и сворачиваются в список из одного действия.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure -R schedule`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/schedule_table.hpp core/test/test_schedule_table.cpp
git commit -m "core: a schedule carries a list of actions; an edit does not make it fire twice"
```

---

### Task 5: Таблица отложенных действий

**Files:**
- Modify: `core/include/core/timer_table.hpp`
- Test: `core/test/test_timer_table.cpp`

**Interfaces:**
- Consumes: `core::Action` (задача 1).
- Produces:
  ```cpp
  template <std::size_t MaxTimers = 32>
  class TimerTable {
   public:
    struct Timer {
      bool          active = false;
      std::uint8_t  owner = 0;     // id автоматизации, которой принадлежит это действие
      bool          visible = false; // true = это таймер, который завёл человек (у него есть карточка)
      char          name[31] = {}; // только у visible; дублируется по строкам одного таймера — это дешевле второй таблицы
      Action        action{};
      std::uint32_t when_monotonic_ms = 0;
      std::uint64_t deadline_epoch_s = 0;
      bool          has_wall_deadline = false;
    };
    int arm(std::uint8_t owner, bool visible, const char* name, const Action& a,
            std::uint32_t now_monotonic_ms, std::uint64_t now_epoch_s = 0) noexcept;  // -1 = полна
    std::size_t cancel_owner(std::uint8_t owner) noexcept;  // сколько снято
    bool has_owner(std::uint8_t owner) const noexcept;
    static constexpr std::uint8_t kVersion = 3;
  };
  ```
  Прежний `schedule(entity, attr, value, delay_ms, …)` **удаляется** — его зовёт только `app_requests::timer_add`, который в задаче 7 переписывается.

- [ ] **Step 1: Write the failing tests** in `core/test/test_timer_table.cpp`

```cpp
TEST_CASE("cancel_owner takes away every pending action of one automation and leaves the rest")
TEST_CASE("a full table refuses to arm") {
  // 32 строки заняты; arm возвращает -1
}
TEST_CASE("a v2 blob loads as one visible row whose delay became the action's")
TEST_CASE("a v3 blob keeps the remaining delay, not an absolute moment") {
  // save при now_ms = X, load при now_ms = 0: остаток тот же
}
TEST_CASE("an overdue row older than kDefaultMaxOverdueSeconds is dropped on restore")
```

- [ ] **Step 2: Run them to verify they fail**

Run: `ctest --test-dir build --output-on-failure -R timer`
Expected: FAIL

- [ ] **Step 3: Implement in `core/include/core/timer_table.hpp`**

Ёмкость по умолчанию 8 → 32. Запись v3: `owner u8 | visible u8 | name[31] | action (13) | remaining_ms u32 | has_wall u8 | deadline_epoch u64`. v1/v2 читаются как раньше и становятся строками с `visible = true`, `owner = 0` (номер выдаст владелец таблицы при миграции), `delay_s` прежнего таймера — в `action.delay_s`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure -R timer`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/timer_table.hpp core/test/test_timer_table.cpp
git commit -m "core: the timer table holds pending actions with an owner"
```

---

### Task 6: Бегунок действий — «сейчас или потом», в одном месте

**Files:**
- Create: `core/include/core/action_runner.hpp`
- Create: `core/test/test_action_runner.cpp`
- Modify: `core/test/CMakeLists.txt`

**Interfaces:**
- Consumes: `core::ActionList` (задача 1), `TimerTable` (задача 5).
- Produces:
  ```cpp
  namespace core {
  enum class ActionFail : std::uint8_t { NoRoom, GoneAway };
  template <typename Pending>
  class ActionRunner {
   public:
    using SendFn = bool (*)(void* ctx, const Action& a);  // отправить сейчас; false = цели больше нет
    using FailFn = void (*)(void* ctx, const Action& a, ActionFail why);
    ActionRunner(Pending& pending, SendFn send, void* send_ctx) noexcept;
    void set_fail_hook(FailFn fn, void* ctx) noexcept;
    // Снимает висящие действия этой автоматизации, затем шлёт всё с delay_s == 0 и
    // откладывает остальное. Возвращает, сколько отложено.
    std::size_t run(std::uint8_t id, bool visible, const char* name, const ActionList& l,
                    std::uint32_t now_ms, std::uint64_t now_epoch_s) noexcept;
    void cancel(std::uint8_t id) noexcept;
    // Срок вышел: отправить это действие (или сообщить об отказе).
    void fire(const Action& a) noexcept;
  };
  }
  ```

- [ ] **Step 1: Write the failing tests** in `core/test/test_action_runner.cpp`

```cpp
TEST_CASE("actions with no delay go out at once, the rest are armed") {
  // список: [сразу, через 1800] -> одна отправка, одна висящая строка
}

TEST_CASE("running the same automation again restarts its countdown") {
  // run(id) в t=0, run(id) в t=600: висящая строка одна, срок считается от 600
}

TEST_CASE("cancel takes away what was pending") {
  // run(id); cancel(id); has_owner(id) == false
}

TEST_CASE("an action whose target is gone is reported, not sent into the void") {
  // SendFn возвращает false -> FailFn вызван с ActionFail::GoneAway
}

TEST_CASE("when there is no room the action is reported, not dropped in silence") {
  // таблица заполнена -> FailFn с ActionFail::NoRoom, run не падает
}

TEST_CASE("one automation's actions do not cancel another's") {
  // run(1), run(2), run(1) снова: висящее у 2 на месте
}
```

- [ ] **Step 2: Run them to verify they fail**

Run: `ctest --test-dir build --output-on-failure -R action_runner`
Expected: FAIL

- [ ] **Step 3: Implement `core/include/core/action_runner.hpp`**

`run` начинается с `pending.cancel_owner(id)` — это и есть «новое срабатывание перезапускает отсчёт» (§4.2 спецификации). Порядок действий сохраняется. Бегунок ничего не знает ни про реестр, ни про диспетчер: он только зовёт `SendFn`.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure -R action_runner`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/action_runner.hpp core/test/test_action_runner.cpp core/test/CMakeLists.txt
git commit -m "core: one place decides what goes out now and what waits"
```

---

### Task 7: Один набор вызовов — `automation.*`

**Files:**
- Modify: `core/include/core/app_requests.hpp`
- Test: `core/test/test_app_requests.cpp`

**Interfaces:**
- Consumes: всё из задач 1–6.
- Produces:
  ```cpp
  // Таблицу выбирает хаб: "when" -> правило, "time"/"date" -> расписание, только "then" -> таймер.
  enum class AutoKind : std::uint8_t { Rule, Schedule, Timer };
  template <typename Reg, typename Scenes, typename Groups, typename Reader>
  bool parse_action_list(const Reg& reg, const Scenes& scenes, const Groups& groups,
                         const Reader& r, int then_token, ActionList& out, Outcome& fail);
  template <typename … > Outcome automation_add(…, std::uint8_t& id_out);
  template <typename … > Outcome automation_set(…);
  template <typename … > Outcome automation_del(…);
  template <typename … > Outcome automation_enable(…);
  ```
  Прежние `rule_add/rule_del/schedule_add/schedule_del/timer_add/timer_cancel` **удаляются**.

- [ ] **Step 1: Write the failing tests** in `core/test/test_app_requests.cpp`

```cpp
TEST_CASE("the hub picks the table from what starts the automation") {
  // {"when":…}      -> Rule
  // {"time":"23:00"} -> Schedule
  // только {"then":[…]} с after -> Timer
}
TEST_CASE("then takes a list, and each item may carry its own after")
TEST_CASE("an action may be a device, a scene or a visible group")
TEST_CASE("more than eight actions is refused with table_full")
TEST_CASE("a read-only attribute in then is refused with read_only")
TEST_CASE("after longer than seven days is refused with bad_args")
TEST_CASE("a name that is not a valid entity name is refused")
TEST_CASE("automation.set on an id nobody has is not_found")
TEST_CASE("automation.enable on a timer is refused: a one-off has no switch")
TEST_CASE("automation.del by id removes that one, and the others keep their ids")
```

- [ ] **Step 2: Run them to verify they fail**

Run: `ctest --test-dir build --output-on-failure -R app_requests`
Expected: FAIL

- [ ] **Step 3: Implement in `core/include/core/app_requests.hpp`**

Разбор `when` / `between` / `and` / `cooldown_s` переносится из `rule_add` без изменений смысла; разбор времени и дней — из `schedule_add`. Новое — `parse_action_list`: каждый элемент это `{entity, attr, value}`, либо `{scene}`, либо `{group, op}`; `after` по умолчанию 0. `automation_set` зовёт `replace_by_id` соответствующей таблицы (не «удалить и добавить»: иначе теряется `last_fired_day`, см. §4.7 спецификации).

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/app_requests.hpp core/test/test_app_requests.cpp
git commit -m "protocol: one family of automation requests, addressed by id"
```

---

### Task 8: Снимок — один раздел `automations`

**Files:**
- Modify: `core/include/core/app_protocol.hpp`
- Test: `core/test/test_app_protocol.cpp`

**Interfaces:**
- Produces:
  ```cpp
  struct AutomationView {
    std::uint8_t id; const char* kind;   // "rule" | "schedule" | "timer"
    const char* name; bool enabled;
    // триггер (по виду), список действий, окно, условие, кулдаун, left_s у таймера
  };
  void write_automation(JsonWriter& w, const AutomationView& v) noexcept;
  enum class Section : std::uint8_t { Entities, Chips, Automations, Scenes, Buttons, Groups };
  inline constexpr int kSections = 6;
  ```
  `write_rule`, `write_schedule`, `write_timer` и секции `Rules`/`Schedules`/`Timers` **удаляются**.

- [ ] **Step 1: Write the failing tests** in `core/test/test_app_protocol.cpp`

```cpp
TEST_CASE("an automation is written with its id, kind, name, switch and action list")
TEST_CASE("an action carries after only when it is not zero")
TEST_CASE("a scene action is written by name, a group action by id")
TEST_CASE("a timer carries left_s and no enabled")
```

- [ ] **Step 2: Run them to verify they fail**

Run: `ctest --test-dir build --output-on-failure -R app_protocol`
Expected: FAIL

- [ ] **Step 3: Implement in `core/include/core/app_protocol.hpp`**

Форма — из §5.2 спецификации. Куски `write_rule` (окно, условие, кулдаун) и `write_schedule` (дни и дата) переносятся как есть.

- [ ] **Step 4: Run tests to verify they pass**

Run: `ctest --test-dir build --output-on-failure -R app_protocol`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add core/include/core/app_protocol.hpp core/test/test_app_protocol.cpp
git commit -m "protocol: one automations section in the snapshot"
```

---

### Task 9: Мозг — хранение, бегунок, отпечаток

**Files:**
- Modify: `firmware/brain-s3/main/main.cpp`

**Interfaces:**
- Consumes: задачи 1–8.
- Produces: `run_automation(std::uint8_t id, bool visible, const char* name, const core::ActionList&)` в главном цикле; `g_runner`; `AppSource::Section::Automations`.

- [ ] **Step 1: Wire the storage**

`persist_rules` / `restore_rules`, `persist_schedules` / `restore_schedules`, `persist_timers` / `restore_timers` пишут и читают v3; буферы считаются от худшего случая (`kHeaderSize + N * максимальная запись`), как сейчас. При загрузке `IdSpace` набирает счётчик из заголовков всех трёх блобов и видит каждый прочитанный номер; автоматизации без номера (миграция с v1/v2) получают его здесь, по порядку: правила, расписания, таймеры.

- [ ] **Step 2: Wire the runner**

`core::ActionRunner` живёт в главном цикле; его `SendFn` ходит в `Dispatcher::send`, а сцену и группу кладёт в уже существующие `g_scene_q` / `g_group_q`. `RuleEngine::set_actions_hook` **только кладёт `(id, список)` в очередь** — правила считаются на задаче UART, которой нельзя трогать реестр, диспетчер и NVS. `ScheduleTable::poll` и выход срока у `TimerTable` зовут бегунок прямо, они уже на главном цикле.

- [ ] **Step 3: Wire the requests**

`automation.add/set/del/enable` в обработчике запросов; каждая удавшаяся правка сохраняет свой блоб и вызывает структурную рассылку. Снятие висящих действий при правке, выключении и удалении — через `ActionRunner::cancel(id)`.

- [ ] **Step 4: Put every new field in the fingerprint**

`AppSource::fingerprint()` перемешивает отрисованный JSON автоматизаций (как сейчас для правил и расписаний) — значит `name`, `enabled`, `id` и каждое действие с `after` попадают туда сами, **если** они есть в `write_automation`. Проверить это глазами: ровно здесь иконка группы сохранялась в NVS и не доезжала до приложения.

- [ ] **Step 5: Build**

Run: `cd firmware/brain-s3 && pio run`
Expected: SUCCESS, 0 предупреждений.

- [ ] **Step 6: Commit**

```bash
git add firmware/brain-s3/main/main.cpp
git commit -m "brain: store, run and announce automations with action lists"
```

---

### Task 10: Мозг — консоль и история

**Files:**
- Modify: `firmware/brain-s3/main/main.cpp`

**Interfaces:**
- Consumes: задача 9.

- [ ] **Step 1: Rework the console verbs**

`rule add …`, `at …`, `in …`, `rule del`, `unschedule` заменяются на `automation` (список), `automation add …`, `automation del <id>`, `automation on|off <id>`. Прежние имена можно оставить псевдонимами — на усмотрение исполнителя.

- [ ] **Step 2: History carries the id**

`ev_attr(core::EventKind::Rule, …, slot)` и его спутники у расписаний и таймеров передают **id** автоматизации вместо номера слота.

- [ ] **Step 3: Write the renumbering milestone**

При миграции (прочитан блоб v1 или v2 хотя бы одной из трёх таблиц) в журнал пишется одна запись-веха: события старше неё приложение не связывает с автоматизацией (§4.8 спецификации).

- [ ] **Step 4: Build and check on the rig**

Run: `cd firmware/brain-s3 && pio run -t upload` (порт закреплён в `platformio.ini`), затем `python3 scripts/kcon.py --watch`
Expected: хаб поднялся, `automation` печатает перенесённые автоматизации, их номера непусты, прежние правила и расписания на месте.

- [ ] **Step 5: Commit**

```bash
git add firmware/brain-s3/main/main.cpp
git commit -m "brain: one console verb for automations; history points at ids"
```

---

### Task 11: Приложение — модель черновика

**Files:**
- Modify: `app/src/model/automation.ts`, `app/src/protocol/messages.ts`, `app/src/protocol/store.ts`, `app/src/protocol/cache.ts`
- Test: `app/test/automation.test.ts`, `app/test/store.test.ts`, `app/test/cache.test.ts`

**Interfaces:**
- Produces:
  ```ts
  export interface ActionDraft { option: AttrOption | null; value: string; scene?: string | null; group?: number | null; after: number; }
  export interface AutomationDraft { id: number | null; name: string; enabled: boolean;
    kind: TriggerKind; trigger: ConditionDraft | null; conditions: ConditionDraft[];
    actions: ActionDraft[]; /* время, дни, дата, окно, cooldown_s — как сейчас */ }
  export function emptyAutomationDraft(kind: TriggerKind): AutomationDraft;
  export function automationRequest(d: AutomationDraft): { op: 'automation.add' | 'automation.set'; args: Record<string, unknown> } | string;
  export function automationToSentence(d: AutomationDraft, ctx: …): string;
  export function suggestName(d: AutomationDraft, ctx: …): string;
  export function draftFromAutomation(a: Automation, ctx: …): AutomationDraft;  // для правки
  ```
  `PRESET_AUTOMATIONS` и `draftRequest` удаляются.

- [ ] **Step 1: Write the failing tests** in `app/test/automation.test.ts`

```ts
it('sends automation.add with a list of actions, each with its own after')
it('sends automation.set, not add, when the draft already has an id')
it('reads an automation from the hub back into a draft that produces the same request')
it('suggests a name from the scenario when the person has not typed one')
it('says what is missing when an action has no device')
it('refuses more than eight actions with words, not a hub error')
```

- [ ] **Step 2: Run them to verify they fail**

Run: `cd app && npx vitest run test/automation.test.ts`
Expected: FAIL

- [ ] **Step 3: Implement the model and the snapshot shape**

`messages.ts`: тип `Automation` с `id`, `kind`, `name`, `enabled`, `actions[]`; `store.ts` держит один список `automations` вместо `rules`/`schedules`/`timers`; `cache.ts` кладёт его в кэш состояния (иначе при обрыве связи список автоматизаций опустеет).

- [ ] **Step 4: Run tests to verify they pass**

Run: `cd app && npx vitest run && npx tsc --noEmit`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add app/src/model/automation.ts app/src/protocol app/test
git commit -m "app: an automation draft is a list of actions with delays"
```

---

### Task 12: Приложение — лента времени в редакторе

**Files:**
- Create: `app/src/ui/AutomationTimeline.tsx`
- Modify: `app/src/ui/AutomationBuilder.tsx`
- Test: `app/test/ui-automation.test.tsx`

**Interfaces:**
- Consumes: `AutomationDraft`, `ActionDraft` (задача 11).
- Produces: `<AutomationTimeline actions={…} onChange={…} entities={…} scenes={…} groups={…} />` — действия, сгруппированные по `after`, с заголовком группы («NOW», «AFTER 30 MINUTES»), «+ Add a step later» и строкой действия, которая держит несколько устройств сразу.

- [ ] **Step 1: Write the failing tests** in `app/test/ui-automation.test.tsx`

```tsx
it('groups actions by their delay and heads each group with the delay')
it('turning off three plugs is one row with three devices, and sends three actions')
it('adding a later step asks for the delay and puts the action in its own group')
it('never says "scene" or "group" on the way to several devices')
it('the sentence under the blocks names every action and its delay')
```

- [ ] **Step 2: Run them to verify they fail**

Run: `cd app && npx vitest run test/ui-automation.test.tsx`
Expected: FAIL

- [ ] **Step 3: Implement the timeline**

Раскладка — макет B из §6.1 спецификации: вертикальная линия с точками слева, заголовок группы акцентным цветом, карточки действий внутри. Задержка выбирается уже существующим `DurationWheel`. Геометрия и цвета — из `app/src/ui/theme.tsx`, как во всех остальных карточках.

- [ ] **Step 4: Run tests to verify they pass**

Run: `cd app && npx vitest run && npx tsc --noEmit`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add app/src/ui/AutomationTimeline.tsx app/src/ui/AutomationBuilder.tsx app/test/ui-automation.test.tsx
git commit -m "app: the editor reads as a timeline of steps"
```

---

### Task 13: Приложение — список и правка

**Files:**
- Modify: `app/src/ui/AutomationsScreen.tsx`, `app/src/ui/AutomationEditor.tsx`
- Create: `app/test/ui-automation-edit.test.tsx`

**Interfaces:**
- Consumes: `draftFromAutomation` (задача 11), `AutomationTimeline` (задача 12).

- [ ] **Step 1: Write the failing tests** in `app/test/ui-automation-edit.test.tsx`

```tsx
it('a card shows the name, a summary of the steps and a switch')
it('the switch sends automation.enable and does not delete anything')
it('tapping a card opens the editor filled in')
it('saving an edit sends automation.set with the same id, not a second automation')
it('delete lives inside the editor and asks twice')
it('a card without a name falls back to the sentence')
```

- [ ] **Step 2: Run them to verify they fail**

Run: `cd app && npx vitest run test/ui-automation-edit.test.tsx`
Expected: FAIL

- [ ] **Step 3: Implement the list and the edit mode**

Карточка — §6.2 спецификации: имя, строка шагов с пилюлями задержек, тумблер. Кнопка удаления уходит с карточки вниз экрана правки.

- [ ] **Step 4: Run tests to verify they pass**

Run: `cd app && npx vitest run && npx tsc --noEmit`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add app/src/ui app/test/ui-automation-edit.test.tsx
git commit -m "app: automations can be named, switched off and edited"
```

---

### Task 14: Приложение — рецепты вместо двух списков подсказок

**Files:**
- Create: `app/src/model/recipes.ts`, `app/test/recipes.test.ts`
- Delete: `app/src/model/suggestions.ts`, `app/test/suggestions.test.ts`, `app/src/ui/Suggestions.tsx`, `app/src/ui/AutomationChooser.tsx`
- Modify: `app/src/ui/NewAutomation.tsx`

**Interfaces:**
- Produces:
  ```ts
  export interface Recipe { id: string; icon: GlyphName; title: string;
    /** Из чего он собран в этом доме: "You have a phone and 3 lights". */ detail: string;
    /** Заполненный черновик и места, где выбор настоящий. */
    build(home: HomeState): { draft: AutomationDraft; ask: { slot: number; candidates: AttrOption[] } | null } | null; }
  export function recipesFor(home: HomeState): Recipe[];
  ```

- [ ] **Step 1: Write the failing tests** in `app/test/recipes.test.ts`

```ts
it('offers nothing a home cannot run')
it('"light on when I arrive" fills in the phone and the light, not an empty form')
it('"plugs off when I leave" fills in every plug as separate actions')
it('"the heater off after half an hour" fills in the device and a 30 minute delay')
it('asks which light when there are three, and recommends one first')
it('asks nothing when there is only one candidate')
```

- [ ] **Step 2: Run them to verify they fail**

Run: `cd app && npx vitest run test/recipes.test.ts`
Expected: FAIL

- [ ] **Step 3: Implement the recipes and the single entry screen**

Рецепты из таблицы §6.3 спецификации. `NewAutomation.tsx` становится единственным входом: список рецептов + «Build it yourself». Выбор, который рецепт не смог сделать один, показывается сразу листом на том месте (§6.3), рекомендованный — первым.

- [ ] **Step 4: Run tests to verify they pass**

Run: `cd app && npx vitest run && npx tsc --noEmit`
Expected: PASS

- [ ] **Step 5: Commit**

```bash
git add -A app/src app/test
git commit -m "app: suggestions become recipes that know this home"
```

---

### Task 15: Инструмент проверки и документация

**Files:**
- Modify: `app/tools/hub-check.ts`, `docs/app-protocol.md`, `docs/automations.md`, `docs/overview.md`, `CLAUDE.md`

- [ ] **Step 1: Rework `hub-check`**

Прежние проверки `rule.add` / `schedule.add` / `timer.add` переводятся на `automation.*`; добавляются: автоматизация с двумя действиями и задержкой приезжает в снимке целиком; `automation.set` правит на месте и не плодит вторую; `automation.enable` виден всем клиентам; `automation.del` по чужому id — `not_found`.

- [ ] **Step 2: Update the docs**

`docs/app-protocol.md` §4–5 — новая форма вызовов и раздел снимка. `docs/automations.md` — отметить, что §2 отменён этим изменением, со ссылкой на спецификацию.

- [ ] **Step 3: Run everything**

```bash
cmake --build build && ctest --test-dir build --output-on-failure
cd app && npx vitest run && npx tsc --noEmit
./scripts/test-counts.sh --write
```
Expected: всё зелёное, таблица чисел в `docs/overview.md` обновлена.

- [ ] **Step 4: Check it against the real hub**

Run: `cd app && npm run hub-check -- --mutate` (адрес и токен хаба — как обычно)
Expected: все проверки пройдены; на консоли хаба видны созданные автоматизации.

- [ ] **Step 5: Commit**

```bash
git add app/tools/hub-check.ts docs CLAUDE.md
git commit -m "docs: automations with action lists, delays and editing"
```

---

## Self-Review

- **Покрытие спецификации.** §4.1 → задача 1; §4.2 → задача 6; §4.3 → задачи 3–5; §4.4 → задача 5; §4.5–4.6 → задачи 3–5, 9; §4.7 → задачи 4, 7; §4.8 → задача 10; §4.9 → задачи 6, 9; §5 → задачи 7, 8; §6.1 → задача 12; §6.2 → задача 13; §6.3 → задача 14; §6.4 → задачи 11–14. Пропусков не нашёл.
- **Согласованность имён.** `ActionList`, `Action.delay_s`, `IdSpace::alloc`, `replace_by_id`, `cancel_owner`, `ActionRunner::run`, `write_automation`, `automationRequest`, `draftFromAutomation` — одни и те же во всех задачах, где встречаются.
- **Review Focus.** Каждый из пяти пунктов имеет тест в задаче-владельце (3/4/5 — миграции, 6 — исчезнувшая цель и полная таблица, 5 — перезагрузка, 6/7 — выключение и удаление).
- **Соразмерность.** План короче спецификации по объёму кода: тела функций не переписаны, даны сигнатуры, имена тестов и утверждения.
