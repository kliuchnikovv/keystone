# Группы устройств — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** несколько устройств становятся одной вещью, которую можно включить, выключить и переключить — клавишей пульта и плиткой в комнате.

**Architecture:** новая портативная таблица `core::GroupTable` рядом со сценами и комнатами; действие клавиши указывает на группу тем же приёмом, которым уже ездит сцена (зарезервированная цель `kGroupTarget` + id в однобайтовом `Binding::attr`), поэтому формат действия не меняется. Правило переключения и выбор участников, которым нужна команда, — портативные функции ядра с хост-тестами; прошивка и приложение только зовут их.

**Tech Stack:** C++17 (`core/`, host-tested via doctest/ctest), ESP-IDF 5.5 (`firmware/brain-s3`), TypeScript + React Native (`app/`, vitest).

**Spec:** `docs/superpowers/specs/2026-12-24-device-groups-design.md`

## Global Constraints

- `core/` — портативный C++17, **без зависимостей от радио и ESP-IDF**, без аллокаций, фиксированная ёмкость (SPEC §3).
- Ёмкость: **16 групп по 8 участников**, общая для видимых и невидимых (spec §5.6).
- id группы — **u8** (1..255): он едет в `Binding::attr`, который однобайтовый.
- Зарезервированная цель `kGroupTarget = 0xFFFD` (у сцены — `kSceneTarget = 0xFFFE`).
- Участник — только сущность с **записываемым `on_off`**; группа умеет только on/off.
- Неизвестное значение участника считается **за включено** (spec §5.1).
- Команда уходит только тем, чьё известное значение отличается от целевого, и всем неизвестным.
- Имя: правила имени устройства (`valid_entity_name`), **пустое допустимо только при `visible: false`**.
- Все команды идут через `CommandDispatcher::send`, чтобы желаемое состояние, сверка и история работали.
- Код и комментарии — по-английски, как во всём репозитории; 2 пробела, `-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion`.

## Review Focus

1. **id переиспользован после удаления** — группа удалена, её id выдан новой, а действие клавиши всё ещё указывает на этот id: клавиша начнёт щёлкать чужие лампы. (Задача 3: `group.del` отказывает, пока группа в деле; Задача 1: освобождённый id выдаётся последним.)
2. **Блоб NVS от прежней сборки** — ключа `groups` нет вовсе, либо блоб обрезан: таблица должна стать пустой, а не мусорной. (Задача 1.)
3. **Участник исчез между сохранением и применением** (unpair, чип молчит) — применение пропускает его, а не падает и не считает группу пустой. (Задача 2.)
4. **`button.set {group}` на несуществующую группу** — отказ словами, а не действие в никуда. (Задача 3.)
5. **Снимок с 16 группами** — секция `groups` разрезается по частям, элемент целиком влезает в кадр 4 КБ. (Задача 4.)

---

### Task 1: `core::GroupTable` — таблица групп

**Files:**
- Create: `core/include/core/group_table.hpp`
- Create: `core/test/test_group_table.cpp`
- Modify: `core/test/CMakeLists.txt` (добавить файл в список тестов — посмотреть, как добавлен `test_scene_table.cpp`)

**Interfaces:**
- Consumes: `hubproto::Value`, `core/endian.hpp` — как `core/scene_table.hpp`.
- Produces:
  - `inline constexpr std::uint16_t core::kGroupTarget = 0xFFFD;`
  - `template <std::size_t MaxGroups = 16, std::size_t MaxMembers = 8> class core::GroupTable`
  - `struct Group { bool active; std::uint8_t id; bool visible; char name[kNameCap]; char room[kRoomCap]; std::uint8_t count; std::uint16_t members[MaxMembers]; }`, `kNameCap = 24`, `kRoomCap = 24`
  - `int put(std::uint8_t id, const char* name, bool visible, const char* room, const std::uint16_t* members, std::size_t n) noexcept` — `id == 0` завести новую (id выдаётся), иначе заменить ту; возвращает слот или -1
  - `std::uint8_t id_at(int slot) const noexcept`
  - `bool remove(std::uint8_t id) noexcept`
  - `const Group* find_by_id(std::uint8_t id) const noexcept`, `const Group* get(std::size_t slot) const noexcept`, `std::size_t active_count() const noexcept`
  - `bool drop_member(std::uint16_t entity) noexcept` — убрать из всех групп; группа, оставшаяся без участников, удаляется; true, если что-то изменилось
  - `bool holds(std::uint16_t entity, bool visible_only) const noexcept`
  - `std::size_t save(std::uint8_t* buf, std::size_t cap) const noexcept`, `bool load(const std::uint8_t* buf, std::size_t len) noexcept`
  - `kMagic = 0x4752 ('GR')`, `kVersion = 1`, `kHeaderSize = 6`, `kEntryWire = 1 + 1 + kNameCap + kRoomCap + 1 + MaxMembers * 2`

- [ ] **Шаг 1: написать падающие тесты** в `core/test/test_group_table.cpp`:

```cpp
TEST_CASE("GroupTable keeps a group and gives it a stable id")      // put(0,…) -> id != 0; find_by_id
TEST_CASE("GroupTable replaces a group by id and keeps that id")    // put(id,…) с другим составом
TEST_CASE("GroupTable refuses an empty member list and more than 8")
TEST_CASE("GroupTable refuses a visible group with no name, and allows an invisible one")
TEST_CASE("GroupTable fills up at 16 groups")                       // 17-я -> -1
TEST_CASE("GroupTable hands out the id of a deleted group last")    // Review Focus 1:
    // удалить первую из трёх, завести новую -> её id НЕ равен удалённому, пока свободны другие
TEST_CASE("GroupTable drops a device from every group")             // drop_member
TEST_CASE("GroupTable deletes a group that lost its last member")
TEST_CASE("GroupTable survives save and load")                      // состав, имена, комнаты, видимость, id
TEST_CASE("GroupTable load rejects a bad blob and leaves the table empty")  // Review Focus 2:
    // пустой буфер, чужой magic, чужая версия, обрезанный блоб, count > MaxMembers -> load()==false, active_count()==0
```

- [ ] **Шаг 2: убедиться, что тесты падают**

Run: `cmake --build build && ctest --test-dir build -R group_table --output-on-failure`
Expected: сборка падает — `core/group_table.hpp` не существует.

- [ ] **Шаг 3: написать `core/include/core/group_table.hpp`**

По образцу `core/include/core/scene_table.hpp` (там же взять приёмы `free_id()`, ограниченную загрузку и запись блоба). Имя проверять через `valid_entity_name` из `core/app_requests.hpp`? — **нет**, ядро таблицы не должно зависеть от разбора запросов: проверка «имя непустое и не длиннее `kNameCap-1`» живёт в таблице, а правила символов — в задаче 3, на входе протокола.

- [ ] **Шаг 4: убедиться, что тесты проходят**

Run: `ctest --test-dir build -R group_table --output-on-failure`
Expected: PASS; затем полный `ctest --test-dir build` — тоже зелёный.

- [ ] **Шаг 5: коммит**

```bash
git add core/include/core/group_table.hpp core/test/test_group_table.cpp core/test/CMakeLists.txt
git commit -m "feat(core): a table of device groups"
```

---

### Task 2: правило переключения группы

**Files:**
- Modify: `core/include/core/group_table.hpp` (свободные функции под классом)
- Modify: `core/test/test_group_table.cpp`

**Interfaces:**
- Consumes: `GroupTable::Group` из задачи 1.
- Produces:
  - `enum class core::GroupOp : std::uint8_t { On, Off, Toggle };`
  - `template <typename Known> bool core::group_target(const Group& g, GroupOp op, Known&& known) noexcept` — `known(std::uint16_t entity, bool& on) -> bool` (false = значение неизвестно). Для `Toggle`: включённым считается участник, чьё значение `true` **или неизвестно**; если такой есть — цель `false`, иначе `true`.
  - `template <typename Known, typename Send> std::size_t core::apply_group(const Group& g, bool target, Known&& known, Send&& send)` — `send(std::uint16_t entity) -> bool`; шлёт тем, чьё известное значение отличается от `target`, и всем неизвестным; возвращает число принятых.

- [ ] **Шаг 1: написать падающие тесты**

```cpp
TEST_CASE("a group with one lamp on goes off")                 // Toggle, {on, off} -> target false
TEST_CASE("a group with every lamp off goes on")               // Toggle -> true
TEST_CASE("a group whose state is unknown goes off")           // все known()==false -> target false
TEST_CASE("On and Off ignore the current state")               // GroupOp::On -> true всегда
TEST_CASE("apply_group skips a device that is already there")  // известный == target -> send не зван
TEST_CASE("apply_group commands a device whose state is unknown")
TEST_CASE("apply_group skips a member the hub no longer knows") // Review Focus 3:
    // send() возвращает false для исчезнувшего участника -> он не считается принятым, остальные идут
```

- [ ] **Шаг 2: убедиться, что тесты падают**

Run: `ctest --test-dir build -R group_table --output-on-failure`
Expected: сборка падает — `group_target` не объявлена.

- [ ] **Шаг 3: написать `group_target` и `apply_group`**

- [ ] **Шаг 4: убедиться, что тесты проходят**

Run: `ctest --test-dir build --output-on-failure`

- [ ] **Шаг 5: коммит**

```bash
git add core/include/core/group_table.hpp core/test/test_group_table.cpp
git commit -m "feat(core): which way a group toggles, and who gets the command"
```

---

### Task 3: операции протокола `group.*` и ссылка клавиши на группу

**Files:**
- Modify: `core/include/core/app_requests.hpp` (рядом со `scene_put`/`scene_del`/`scene_apply`, ~строки 800–880; и `button_set`, строка 360)
- Modify: `core/test/test_app_requests.cpp`

**Interfaces:**
- Consumes: `GroupTable`, `GroupOp`, `group_target`, `apply_group` (задачи 1–2); `Outcome`, `Err`, `detail::lookup`, `kOnOffAttr` — уже в файле.
- Produces:
  - `template <typename Reg, typename Groups, typename Reader> Outcome core::app::group_put(const Reg&, Groups&, const Reader&, int args, std::uint8_t& id)`
  - `template <typename Groups, typename Reader, typename InUse> Outcome core::app::group_del(Groups&, const Reader&, int args, InUse&& in_use)`
  - `template <typename Reg, typename Groups, typename Reader, typename Send> Outcome core::app::group_apply(const Reg&, const Groups&, const Reader&, int args, Send&& send)` — `send(entity, attr, value) -> bool`, ответ `Outcome::counts(sent, skipped)`
  - `button_set` получает дополнительный параметр `const Groups& groups` **после** `scenes`.

- [ ] **Шаг 1: написать падающие тесты** в `core/test/test_app_requests.cpp`:

```cpp
TEST_CASE("group.put stores a group and answers with its id")
TEST_CASE("group.put refuses a member without a writable on_off")   // датчик -> Err::BadArgs
TEST_CASE("group.put refuses the same device twice")
TEST_CASE("group.put allows a device that is already in another group")  // spec §5.1: это разрешено
TEST_CASE("group.put refuses a name that is not a device name")     // правила valid_entity_name
TEST_CASE("group.put allows no name when the group is invisible")
TEST_CASE("group.del refuses while a remote uses the group")        // in_use -> Err::BadArgs, текст называет пульт
TEST_CASE("group.apply toggles and reports what went out")          // counts {sent, skipped}
TEST_CASE("group.apply skips a member that is gone")
TEST_CASE("button.set points a key at a group")                     // {op:"toggle", group:7} -> Binding{Toggle, kGroupTarget, attr=7}
TEST_CASE("button.set refuses a group that does not exist")         // Review Focus 4: Err::NotFound, "no such group"
```

- [ ] **Шаг 2: убедиться, что тесты падают**

Run: `ctest --test-dir build -R app_requests --output-on-failure`

- [ ] **Шаг 3: написать операции**

`group.put {id?, name?, members:[…], visible, room?}`: `members` — массив 1..8 id, каждый проверяется `detail::lookup` на существование и записываемый `on_off` типа `Bool`; дубликат — `Err::BadArgs`; `name` — `valid_entity_name`, кроме `visible:false` (тогда пустое имя допустимо); `room` — необязателен, те же ограничения, что в `room_set`. `group.apply {id, op}`: `op` — `on|off|toggle`, цель считает `group_target`, рассылает `apply_group`. В `button_set` ветки `toggle` и `set` принимают `group` вместо `target`: `b.entity = kGroupTarget`, `b.attr = id`.

- [ ] **Шаг 4: убедиться, что тесты проходят**

Run: `ctest --test-dir build --output-on-failure`

- [ ] **Шаг 5: коммит**

```bash
git add core/include/core/app_requests.hpp core/test/test_app_requests.cpp
git commit -m "feat(core): group.put, group.del, group.apply, and a key that points at a group"
```

---

### Task 4: группы в снимке и в описании протокола

**Files:**
- Modify: `core/include/core/app_protocol.hpp` (enum `Section`, строки 1056–1071; `kSections`)
- Modify: `core/test/test_app_protocol.cpp`
- Modify: `docs/app-protocol.md` (§5 — операции; §4 — секция снимка)

**Interfaces:**
- Produces: `Section::Groups` (после `Buttons`), `kSections = 8`, ключ секции `"groups"`.
  Элемент: `{"id":7,"name":"Lights","room":"Office","visible":true,"members":[256,257]}`.
  У невидимой группы `"name"` — пустая строка.

- [ ] **Шаг 1: написать падающие тесты**

```cpp
TEST_CASE("the snapshot carries the groups")                  // источник с 2 группами -> ключ "groups", оба элемента
TEST_CASE("the snapshot splits a long list of groups")        // Review Focus 5:
    // 16 групп по 8 участников при soft_limit кадра -> несколько частей, ни один элемент не разрезан,
    // последняя часть несёт "last":true
```

- [ ] **Шаг 2: убедиться, что тесты падают**

Run: `ctest --test-dir build -R app_protocol --output-on-failure`

- [ ] **Шаг 3: добавить секцию и дописать `docs/app-protocol.md`**

В документе: операции `group.put` / `group.del` / `group.apply` с аргументами, ответами и кодами отказов, секция `groups` в снимке, поле `group` у `button.set`, и правило переключения словами (неизвестное = включено).

- [ ] **Шаг 4: убедиться, что тесты проходят**

Run: `ctest --test-dir build --output-on-failure`

- [ ] **Шаг 5: коммит**

```bash
git add core/include/core/app_protocol.hpp core/test/test_app_protocol.cpp docs/app-protocol.md
git commit -m "feat(core): groups in the snapshot, and the protocol written down"
```

---

### Task 5: прошивка мозга

**Files:**
- Modify: `firmware/brain-s3/main/main.cpp`

**Interfaces:**
- Consumes: всё из задач 1–4.
- Produces: NVS-ключ `groups`; консольная команда `group`; `run_gesture` исполняет действие с `kGroupTarget`.

- [ ] **Шаг 1: завести таблицу** — `using Groups = core::GroupTable<16, 8>;` глобально рядом с `g_buttons` (строка 1564), мьютекс, флаг `g_groups_dirty`, загрузка из NVS при старте и запись из главного цикла — ровно как у `buttons` (строки 1798–1861). Буфер считать от `Groups::save` требуемого размера, не константой.

- [ ] **Шаг 2: исполнение** — функция `run_group(Dispatcher&, Registry&, std::uint8_t id, core::GroupOp op, std::uint32_t now, const char* why)` по образцу `run_scene` (строка 1667): клавиши выполняются в задаче UART, поэтому **только кладёт (id, op) в очередь**, а применяет главный цикл; применение зовёт `group_target` + `apply_group`, каждая команда — через `disp.send` под `CmdSrcScope`. В `run_gesture` (строка 2513) ветки `Op::Toggle` и `Op::Set` при `b.entity == core::kGroupTarget` уходят в `run_group`.

- [ ] **Шаг 3: запросы приложения** — `group.put` / `group.del` / `group.apply` в том же месте, где обрабатываются `scene.*`; `in_use` для `group.del` — новый `ButtonMap::uses_group(std::uint8_t)` (копия `uses_scene`, строка 224, с `Op::Toggle|Op::Set` и `entity == kGroupTarget`; добавить к ней хост-тест в `core/test/test_button_map.cpp`). После любого изменения — пометить таблицу грязной и форсировать структурный ресинк, как делают сцены.

- [ ] **Шаг 4: уборка** — (а) при unpair устройства звать `drop_member` и чистить действия клавиш, указывавшие на удалённую группу (рядом с тем, как сегодня чистятся жесты и сцены); (б) **невидимая группа, на которую не ссылается ни один жест, удаляется** — проверка идёт там же, где сохраняются таблицы групп и пультов.

- [ ] **Шаг 5: консоль** — `group` (список), `group add <имя> <id|имя> …`, `group del <имя>`, `group <имя> on|off|toggle`. Это единственный способ проверить работу на стенде без телефона.

- [ ] **Шаг 6: собрать**

Run: `cd firmware/brain-s3 && pio run -e brain-s3-n16r8`
Expected: SUCCESS, без новых предупреждений.

- [ ] **Шаг 7: коммит**

```bash
git add firmware/brain-s3/main/main.cpp core/include/core/button_map.hpp core/test/test_button_map.cpp
git commit -m "feat(brain): groups in the hub — storage, execution, requests, console"
```

---

### Task 6: модель приложения и mock-хаб

**Files:**
- Modify: `app/src/protocol/messages.ts` (типы), `app/src/protocol/store.ts` (секция снимка), `app/src/protocol/cache.ts` (кэш состояния)
- Create: `app/src/model/groups.ts`
- Modify: `app/src/model/grid.ts` (сетка прячет участников видимых групп)
- Modify: `app/tools/mock-hub/hub.ts`
- Modify/Create: `app/test/groups.test.ts`, `app/test/grid.test.ts`, `app/test/store.test.ts`

**Interfaces:**
- Produces:
  - `export interface Group { id: number; name: string; room: string | null; visible: boolean; members: number[] }` в `messages.ts`; `HomeState.groups: Group[]`
  - `app/src/model/groups.ts`: `groupState(g, entities) -> { on: number; total: number; unknown: number }`, `groupSummary(g, entities) -> string` («3 of 4 on»), `groupsFor(room, groups)`, `hiddenByGroups(groups) -> Set<number>`, `groupRequest(...)` — аргументы `group.put`
  - `ButtonFunction` получает `group?: number`; `functionText` читает группу словами.

- [ ] **Шаг 1: написать падающие тесты**

```ts
// groups.test.ts
it('says how many of a group are on')                       // 3 of 4 on
it('counts a device whose value is unknown as on')          // зеркало правила хаба
it('hides a device that belongs to a visible group')        // hiddenByGroups
it('keeps a device visible when its only group is invisible')
it('reads a key pointing at a group as words')              // functionText -> "Switches Lights"
it('leaves a remote whose only key drives a group as a tile')  // spec §6.9: soleTarget не считает группу
// grid.test.ts
it('leaves a group tile in the grid of its room')
// store.test.ts
it('keeps the groups from the snapshot')
```

- [ ] **Шаг 2: убедиться, что тесты падают**

Run: `cd app && npx vitest run test/groups.test.ts`

- [ ] **Шаг 3: типы, модель, store, кэш и mock-хаб**

Mock-хаб должен отвечать на `group.put`/`group.del`/`group.apply` и отдавать секцию `groups` — иначе экранные тесты задачи 7 проверяют вымысел. Правило «неизвестное = включено» в `groupState` — то же, что в ядре; в комментарии сослаться на §5.1 спецификации, чтобы расхождение было заметно.

- [ ] **Шаг 4: убедиться, что тесты проходят**

Run: `cd app && npx vitest run && npx tsc --noEmit`

- [ ] **Шаг 5: коммит**

```bash
git add app/src app/tools app/test
git commit -m "feat(app): groups in the client model"
```

---

### Task 7: экраны

**Files:**
- Create: `app/src/ui/GroupSheet.tsx`, `app/src/ui/GroupWidget.tsx`
- Modify: `app/src/ui/DevicesScreen.tsx` (плитка группы в сетке; «New group» открывается из меню «+» внизу экрана — `AddMenu.tsx`, строка Group, а не кнопкой под списком), `app/src/ui/ButtonSetupScreen.tsx` («несколько устройств»)
- Modify/Create: `app/test/ui-groups.test.tsx`, `app/test/ui-buttons.test.tsx`

**Interfaces:**
- Consumes: `app/src/model/groups.ts` (задача 6).

- [ ] **Шаг 1: написать падающие тесты**

```tsx
// ui-groups.test.tsx
it('shows a group as a tile with how many of it are on')
it('toggles the whole group on a tap')                  // request('group.apply', {id, op:'toggle'})
it('does not show a device that is inside a visible group')
it('opens the members on a long press, and each one switches by itself')
it('refuses to delete a group a remote uses, in the hub\'s words')   // отказ показан человеку, не проглочен
it('makes a visible group from the plus on the devices screen')      // group.put {visible:true}
// ui-buttons.test.tsx
it('points a key at several devices')                   // «несколько устройств» -> group.put{visible:false} + button.set{group}
it('says the table is full when the hub refuses a new group')        // table_full показан словами
```

- [ ] **Шаг 2: убедиться, что тесты падают**

Run: `cd app && npx vitest run test/ui-groups.test.tsx`

- [ ] **Шаг 3: экраны**

Плитка группы — форма по образцу `DeviceWidget` (`app/src/model/grid.ts` задаёт три формы; выбор формы для группы — решение строителя). Лист группы: участники с отдельными переключателями, состав, имя, комната, удаление. На экране клавиши — пункт «несколько устройств», который сначала создаёт невидимую группу, затем назначает её клавише; если второй запрос отклонён, человек должен это увидеть (хаб уберёт осиротевшую группу сам — задача 5, шаг 4).

- [ ] **Шаг 4: убедиться, что тесты проходят**

Run: `cd app && npx vitest run && npx tsc --noEmit`

- [ ] **Шаг 5: коммит**

```bash
git add app/src app/test
git commit -m "feat(app): a group is a tile in the room, and a key can point at one"
```

---

### Task 8: записать состояние

**Files:**
- Modify: `CLAUDE.md` (запись в § Status), `docs/superpowers/specs/2026-12-24-device-groups-design.md` (статус)

- [ ] **Шаг 1: запись в § Status** — что сделано, числа тестов (`ctest`, `vitest`), и **честно**: на стенде одна переключаемая розетка, поэтому «выключить все» на железе не доказано (спецификация §9).
- [ ] **Шаг 2: коммит**

```bash
git add CLAUDE.md docs/superpowers/specs/2026-12-24-device-groups-design.md
git commit -m "docs: what the groups work covered, and what hardware did not"
```
