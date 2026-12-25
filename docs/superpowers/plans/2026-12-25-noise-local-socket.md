# Noise IK на локальном сокете — план реализации (модель B, часть 1 из 4)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** телефон и хаб говорят в домашней сети через рукопожатие Noise IK; хаб ведёт
список допущенных ключей устройств в NVS, и потерянный телефон вычёркивается поимённо.

**Architecture:** рукопожатие и печать кадров ложатся **под** хаб-протокол: клиент
подключается к тому же сокету `/ws`, шлёт сообщение 1 бинарным кадром, получает
сообщение 2, и дальше каждый кадр запечатан, а внутри — нынешний JSON без изменений.
Поэтому `core/app_protocol.hpp` и логика приложения не трогаются. Портативная часть
(машина состояний, таблица ключей) живёт в `core/`, криптографические примитивы — за
узким интерфейсом с **одной** реализацией на mbedTLS, которая бежит и на чипе, и в
хост-тестах.

**Tech Stack:** C++17 (`core/`, host-tested doctest), ESP-IDF 5.5 + mbedTLS (brain-s3),
TypeScript + React Native (`app/`, vitest), `@noble/curves` и `@noble/ciphers` на телефоне.

**Spec:** [docs/superpowers/specs/2026-12-25-relay-model-b-design.md](../specs/2026-12-25-relay-model-b-design.md)

## Global Constraints

- Набор: **`Noise_IK_25519_AESGCM_SHA256`**. Телефон — инициатор, хаб — отвечающий.
- `CONFIG_MBEDTLS_ECP_RESTARTABLE=n`: умножение точки непрерываемо. Рукопожатие **обязано**
  идти в задаче сервера, **никогда** в главном цикле.
- `core/` — портативный C++17, **ноль зависимостей от ESP-IDF**. mbedTLS подключается как
  обычная библиотека (на хосте через FetchContent, на чипе — компонентом IDF).
- Подменного «тестового» бэкенда криптографии нет: хост-тесты обязаны исполнять тот же
  код, что бежит на железе.
- Продуктовая плата — **N16R8** (`pio run -e brain-s3-n16r8`).
- Ключ телефона **привязан к устройству**: `WHEN_PASSCODE_SET_THIS_DEVICE_ONLY` на iOS и
  эквивалент на Android, в резервную копию не уезжает.
- Молчаливого отката к незапечатанному каналу нет нигде: отказ всегда с объяснением.
- Стиль: C++ — 2 пробела, `snake_case` файлы, сборка с `-Wall -Wextra -Wpedantic
  -Wconversion -Wsign-conversion`; TypeScript — как в `app/src/`.
- Каждая задача заканчивается зелёными `ctest` и (где трогается `app/`) `vitest` + `tsc`.

## Review Focus

Пять классов ввода, которые спецификация подразумевает, но ни одна задача не проверяет
сама собой. Тест на каждый добавлен в задачу, которой принадлежит код.

1. **Переполнение счётчика nonce** — повторное использование nonce в AES-GCM ломает шифр
   полностью. Сессия обязана закрыться, а не завернуть счётчик. → Task 2.
2. **Битый или чужой версии блоб `devkeys`** — хаб обязан загрузиться с пустым списком и
   сказать об этом, а не уйти в загрузочную петлю и не пустить всех подряд. → Task 4.
3. **Обрезанный, раздутый или мусорный кадр рукопожатия** — отвергается без падения и без
   выделения памяти по размеру из кадра. → Task 5.
4. **Отзыв ключа, которым прямо сейчас пользуешься** — живая сессия этого устройства
   обязана закрыться немедленно, иначе «отзыв» не отзыв до перезагрузки. → Task 7.
5. **Несколько рукопожатий разом** — три клиента плюс заявка в очереди не должны ни
   вытеснять друг друга, ни отдавать чужой слот. → Task 9.

---

## Структура файлов

**Создаются**

| Файл | За что отвечает |
|---|---|
| `core/include/core/crypto.hpp` | Узкий интерфейс: X25519, AES-256-GCM, HKDF-SHA256. Только объявления и типы. |
| `core/src/crypto_mbedtls.cpp` | Единственная реализация интерфейса. |
| `core/include/core/noise.hpp` | Типы и API машины состояний Noise IK. |
| `core/src/noise.cpp` | Рукопожатие и транспорт. |
| `core/include/core/device_keys.hpp` | Таблица допущенных ключей (header-only, как `entity_icons.hpp`). |
| `core/test/noise_vectors.hpp` | Опубликованные векторы, переписанные в hex-константы. |
| `core/test/test_crypto.cpp`, `test_noise.cpp`, `test_device_keys.cpp` | Хост-тесты. |
| `cmake/mbedtls.cmake` | Подтягивание mbedTLS в хост-сборку. |
| `app/src/protocol/noise.ts` | Инициатор рукопожатия и печать кадров. |
| `app/src/devicekey.ts` (+ `.web.ts`) | Ключ устройства в связке ключей / IndexedDB. |
| `app/test/noise.test.ts`, `devicekey.test.ts` | Тесты приложения. |

**Меняются**

| Файл | Что в нём |
|---|---|
| `CMakeLists.txt`, `core/CMakeLists.txt`, `core/test/CMakeLists.txt` | Новые исходники и mbedTLS. |
| `firmware/components/core/CMakeLists.txt` | Те же исходники + `REQUIRES mbedtls`. |
| `firmware/brain-s3/main/app_server.{hpp,cpp}` | Бинарные кадры, Noise-отвечающий, очередь заявок. |
| `firmware/brain-s3/main/main.cpp` | NVS `devkeys`, консоль `devices`, `setup.apply` с ключом. |
| `core/include/core/app_requests.hpp` | Операции `device.list` / `device.revoke` / `device.approve`. |
| `app/src/protocol/client.ts` | `SocketLike` с бинарными кадрами, Noise поверх сокета. |
| `app/src/ui/HubScreen.tsx` | Карточка допущенных устройств. |
| `docs/app-protocol.md`, `docs/relay-security.md` | Новый слой и закрытые находки. |

---

### Task 1: Криптографический шов и mbedTLS в хост-сборке

**Files:**
- Create: `core/include/core/crypto.hpp`, `core/src/crypto_mbedtls.cpp`, `cmake/mbedtls.cmake`, `core/test/test_crypto.cpp`
- Modify: `CMakeLists.txt:44-49`, `core/CMakeLists.txt:8-21`, `core/test/CMakeLists.txt`, `firmware/components/core/CMakeLists.txt`

**Interfaces:**
- Produces: в `namespace core::crypto` —
  `struct X25519Key { std::uint8_t b[32]; };`
  `bool x25519_keypair(X25519Key& priv, X25519Key& pub);`
  `bool x25519_dh(const X25519Key& priv, const X25519Key& peer_pub, X25519Key& out);`
  `bool aead_seal(const std::uint8_t key[32], std::uint64_t nonce, const std::uint8_t* ad, std::size_t ad_len, const std::uint8_t* plain, std::size_t plain_len, std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);`
  `bool aead_open(const std::uint8_t key[32], std::uint64_t nonce, const std::uint8_t* ad, std::size_t ad_len, const std::uint8_t* sealed, std::size_t sealed_len, std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);`
  `void hkdf_sha256(const std::uint8_t* salt, std::size_t salt_len, const std::uint8_t* ikm, std::size_t ikm_len, std::uint8_t* out1, std::uint8_t* out2);`
  `bool random_bytes(std::uint8_t* out, std::size_t len);`
  Тег AEAD — 16 байт в конце; nonce Noise — 4 нулевых байта, затем счётчик little-endian (12 байт всего).

- [ ] **Step 1: Написать падающий тест**

`core/test/test_crypto.cpp` — известные ответы, никакой самопроверки «зашифровал-расшифровал»:
- `x25519 matches RFC 7748 section 6.1` — скаляры Alice/Bob из RFC 7748 дают общий секрет `4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742`.
- `aes-256-gcm matches NIST test case` — один вектор из NIST GCM (ключ, nonce, AAD, шифротекст, тег).
- `hkdf-sha256 matches RFC 5869 test case 1`.
- `random_bytes fills the buffer and differs between calls`.

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `cmake -S . -B build && cmake --build build && ctest --test-dir build -R crypto --output-on-failure`
Expected: FAIL — заголовок не найден / цель не собирается.

- [ ] **Step 3: Подключить mbedTLS к хост-сборке**

`cmake/mbedtls.cmake` по образцу `cmake/doctest.cmake`: `find_package` и, если не нашлось,
`FetchContent` с `GIT_TAG v3.6.2` и `GIT_SHALLOW TRUE`. Выключить лишнее
(`ENABLE_PROGRAMS=OFF`, `ENABLE_TESTING=OFF`). Подключать **только** при `BUILD_TESTING`
не получится — `core` линкуется с ним всегда, поэтому `include(cmake/mbedtls.cmake)` в
корневом `CMakeLists.txt` до `add_subdirectory(core)`.

- [ ] **Step 4: Реализовать шов**

`core/src/crypto_mbedtls.cpp`: `mbedtls_ecdh_*` на `MBEDTLS_ECP_DP_CURVE25519`,
`mbedtls_gcm_*`, `mbedtls_hkdf`, `mbedtls_ctr_drbg` с `mbedtls_entropy`. Контекст DRBG —
один на процесс, инициализируется лениво и потокобезопасно. Предупреждения mbedTLS не
должны ломать нашу сборку: цель `core` уже линкует `keystone_warnings` как `PRIVATE`.

- [ ] **Step 5: Прогнать тесты**

Run: `ctest --test-dir build -R crypto --output-on-failure`
Expected: PASS, 4 кейса.

- [ ] **Step 6: Убедиться, что прошивка по-прежнему собирается**

Добавить новые исходники в `firmware/components/core/CMakeLists.txt` и `mbedtls` в его
`REQUIRES`.
Run: `cd firmware/brain-s3 && pio run -e brain-s3-n16r8`
Expected: SUCCESS, 0 предупреждений.

- [ ] **Step 7: Коммит**

```bash
git add core/include/core/crypto.hpp core/src/crypto_mbedtls.cpp cmake/mbedtls.cmake \
        core/test/test_crypto.cpp CMakeLists.txt core/CMakeLists.txt \
        core/test/CMakeLists.txt firmware/components/core/CMakeLists.txt
git commit -m "core: crypto seam (X25519, AES-256-GCM, HKDF) on mbedTLS"
```

---

### Task 2: Рукопожатие Noise IK

**Files:**
- Create: `core/include/core/noise.hpp`, `core/src/noise.cpp`, `core/test/noise_vectors.hpp`, `core/test/test_noise.cpp`
- Modify: `core/CMakeLists.txt`, `core/test/CMakeLists.txt`

**Interfaces:**
- Consumes: всё из `core::crypto` (Task 1).
- Produces: в `namespace core::noise` —
  `inline constexpr std::size_t kMsg1Len = 96;` (e 32 + зашифрованный s 48 + тег полезной нагрузки 16 при пустой нагрузке)
  `inline constexpr std::size_t kMsg2Len = 48;`
  `inline constexpr std::size_t kOverhead = 16;` (тег на транспортный кадр)
  `enum class Role : std::uint8_t { Initiator, Responder };`
  `enum class Status : std::uint8_t { Ok, NeedMore, BadMessage, Unauthorized, NonceExhausted };`
  `class Session` с методами:
  `void begin(Role role, const crypto::X25519Key& own_priv, const crypto::X25519Key& own_pub, const crypto::X25519Key& peer_static_or_zero);`
  `Status write_message(const std::uint8_t* payload, std::size_t len, std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);`
  `Status read_message(const std::uint8_t* in, std::size_t len, std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);`
  `bool handshake_done() const;`
  `const crypto::X25519Key& peer_static() const;` — чей ключ предъявил инициатор; отвечающий сверяет его со списком **после** `read_message` первого сообщения.
  `Status seal(const std::uint8_t* plain, std::size_t len, std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);`
  `Status open(const std::uint8_t* sealed, std::size_t len, std::uint8_t* out, std::size_t out_cap, std::size_t& out_len);`

- [ ] **Step 1: Перенести опубликованные векторы**

`core/test/noise_vectors.hpp`: из набора векторов проекта snow/cacophony взять **все**
кейсы `Noise_IK_25519_AESGCM_SHA256` и записать как hex-строковые константы (статические
ключи и эфемерные ключи обеих сторон, полезные нагрузки, ожидаемые байты сообщений 1 и 2,
и первые два транспортных сообщения в каждую сторону). Источник и его лицензию указать в
шапке файла.

- [ ] **Step 2: Написать падающий тест**

`core/test/test_noise.cpp`:
- `handshake reproduces the published IK vectors` — с подставленными эфемерными ключами
  байты сообщений 1 и 2 и транспортных сообщений совпадают с векторами **бит в бит**.
- `an initiator and a responder agree on keys` — полный проход на случайных ключах,
  текст туда и обратно совпадает.
- `a responder learns which static key knocked` — `peer_static()` равен публичному ключу
  инициатора.
- `a tampered transport frame does not open` — изменение одного байта шифротекста даёт
  `BadMessage`, и сессия после этого не отдаёт открытый текст.
- `a replayed transport frame does not open` — тот же кадр второй раз даёт `BadMessage`
  (счётчик уже ушёл вперёд).
- **Review Focus 1:** `a session that exhausts its nonce refuses to seal` — счётчик
  выставлен в `UINT64_MAX`, `seal()` возвращает `NonceExhausted`, и следующий вызов тоже;
  нуля счётчик не принимает ни при каких условиях.

- [ ] **Step 3: Прогнать и убедиться, что падает**

Run: `cmake --build build && ctest --test-dir build -R noise --output-on-failure`
Expected: FAIL — `core/noise.hpp` не найден.

- [ ] **Step 4: Реализовать `core::noise::Session`**

Протокол Noise IK как он опубликован: имя протокола `Noise_IK_25519_AESGCM_SHA256` в `h`,
`MixHash`/`MixKey`/`EncryptAndHash`/`DecryptAndHash` поверх `core::crypto`, сообщение 1 —
`e, es, s, ss`, сообщение 2 — `e, ee, se`, затем `Split()` на два ключа. Эфемерные ключи
берутся из `crypto::random_bytes`; **только для тестов** — защищённый метод подстановки
эфемерной пары, без публичного API. Буферы фиксированного размера, без аллокаций.

- [ ] **Step 5: Прогнать тесты**

Run: `ctest --test-dir build -R noise --output-on-failure`
Expected: PASS, 6 кейсов.

- [ ] **Step 6: Коммит**

```bash
git add core/include/core/noise.hpp core/src/noise.cpp core/test/noise_vectors.hpp \
        core/test/test_noise.cpp core/CMakeLists.txt core/test/CMakeLists.txt
git commit -m "core: Noise_IK_25519_AESGCM_SHA256 handshake, checked against published vectors"
```

---

### Task 3: Замер на железе (ворота плана)

Спецификация §5.4 даёт оценку 60–160 мс на рукопожатие и 0.5–1 КБ на клиента и прямо
говорит, что это **оценки**. Всё, что дальше, на них опирается — значит их пора узнать.

**Files:**
- Modify: `firmware/brain-s3/main/main.cpp` (временная консольная команда)

**Interfaces:**
- Consumes: `core::noise::Session`, `core::crypto` (Tasks 1–2).

- [ ] **Step 1: Добавить команду `noisebench`**

Консольная команда, которая в **отдельной задаче** (не в главном цикле) прогоняет: 100
операций `x25519_dh`, 20 полных рукопожатий инициатор↔отвечающий, 1000 `seal`/`open` на
кадре 4 КБ. Печатает среднее и худшее время каждого через `esp_timer_get_time()`, а также
`heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` до и после удержания 3 живых сессий.

- [ ] **Step 2: Собрать и прошить**

Run: `cd firmware/brain-s3 && pio run -e brain-s3-n16r8 -t upload`
Expected: SUCCESS; плату искать по MAC (`scripts/flash-all.sh --list`), порты меняются.

- [ ] **Step 3: Снять числа**

Run: `python3 scripts/kcon.py --cmd noisebench`
Записать результат в `docs/superpowers/specs/2026-12-25-relay-model-b-design.md` §5.4,
заменив оценки на замеры и пометив их датой.

- [ ] **Step 4: Ворота**

Если рукопожатие дольше **400 мс**, или сессия стоит больше **2 КБ** внутренней памяти,
или 3 сессии съедают больше **8 КБ** — **остановиться и вернуться к заказчику**: при таких
числах дизайн §5.4 неверен, и выбор шифра (§11) надо пересматривать. Иначе — дальше.

- [ ] **Step 5: Коммит**

```bash
git add firmware/brain-s3/main/main.cpp docs/superpowers/specs/2026-12-25-relay-model-b-design.md
git commit -m "brain: noisebench console command; design doc now carries measured numbers"
```

---

### Task 4: Таблица допущенных ключей

**Files:**
- Create: `core/include/core/device_keys.hpp`, `core/test/test_device_keys.cpp`
- Modify: `core/test/CMakeLists.txt`

**Interfaces:**
- Produces: в `namespace core` —
  `inline constexpr std::size_t kMaxDeviceKeys = 8;`
  `inline constexpr std::size_t kMaxDeviceNameBytes = 15;`
  `enum class DeviceKind : std::uint8_t { Phone = 0, Browser = 1 };`
  `struct DeviceKey { std::uint8_t pub[32]; char name[kMaxDeviceNameBytes + 1]; DeviceKind kind; std::uint32_t added_at; std::uint32_t last_seen; };`
  `class DeviceKeys` с `bool add(const std::uint8_t pub[32], const char* name, DeviceKind kind, std::uint32_t now);`
  `const DeviceKey* find(const std::uint8_t pub[32]) const;`
  `bool remove(const std::uint8_t pub[32]);`
  `void touch(const std::uint8_t pub[32], std::uint32_t now);`
  `std::size_t count() const; const DeviceKey* at(std::size_t i) const;`
  `std::size_t save(std::uint8_t* out, std::size_t cap) const;`
  `bool load(const std::uint8_t* in, std::size_t len);`
  `static void fingerprint(const std::uint8_t pub[32], char out[20]);` — «ABCD-EF12-3456-7890» из первых 10 байт SHA-256 публичного ключа, алфавитом `core::kSetupAlphabet` без похожих символов; это то, что человек сверяет глазами (спец. §5.3, дверь 2).

Образец для формата блоба — `core/include/core/entity_icons.hpp` и `group_table.hpp`:
magic, версия, загрузка «всё или ничего».

- [ ] **Step 1: Написать падающий тест**

`core/test/test_device_keys.cpp`:
- `a key that was added is found, and an unknown key is not`
- `a removed key is no longer found`
- `the table fills up and refuses the ninth key`
- `adding the same key twice replaces the name instead of taking a second slot`
- `save and load round-trip keeps every field`
- `two different keys get different fingerprints, and the same key the same one`
- **Review Focus 2:** `a corrupt blob loads as empty` — три случая в одном кейсе: чужой
  magic, чужая версия, обрезанная середина. Во всех `load()` возвращает `false`, а таблица
  после него **пуста** (а не наполовину заполнена и не с мусором).

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `cmake --build build && ctest --test-dir build -R device_keys --output-on-failure`
Expected: FAIL — заголовок не найден.

- [ ] **Step 3: Реализовать `core::DeviceKeys`**

Header-only, фиксированная ёмкость, без аллокаций, как соседние таблицы.

- [ ] **Step 4: Прогнать тесты**

Run: `ctest --test-dir build -R device_keys --output-on-failure`
Expected: PASS, 7 кейсов.

- [ ] **Step 5: Коммит**

```bash
git add core/include/core/device_keys.hpp core/test/test_device_keys.cpp core/test/CMakeLists.txt
git commit -m "core: the hub's list of allowed device keys"
```

---

### Task 5: Хаб принимает рукопожатие на локальном сокете

**Files:**
- Modify: `firmware/brain-s3/main/app_server.cpp:46-47,243,295-366,449-470,480-498`, `app_server.hpp:54-58`

**Interfaces:**
- Consumes: `core::noise::Session` (Task 2), `core::DeviceKeys` (Task 4).
- Produces: `bool appsrv::set_identity(const core::crypto::X25519Key& priv, const core::crypto::X25519Key& pub);`
  `void appsrv::set_allowed(const core::DeviceKeys* keys);` — сервер только читает таблицу,
  владеет ею главный цикл.
  `void appsrv::set_legacy_token_allowed(bool on);` — отладочная лазейка (спец. §12),
  по умолчанию `false`.
  В `appsrv::Inbound` добавляется `std::uint8_t peer_pub[32];` — кто прислал.

- [ ] **Step 1: Написать падающий тест**

Хост-тестов у `app_server` нет (это ESP-IDF), поэтому проверяемая часть выносится в
`core`: новый кейс в `core/test/test_noise.cpp` —
`a responder refuses a static key that is not in the list`: собрать `DeviceKeys` с одним
ключом, провести рукопожатие от **другого** ключа и убедиться, что решение по
`peer_static()` — отказ, а сессия не переходит в транспорт.
И **Review Focus 3:** `a truncated or oversized handshake message is refused` —
`read_message` на буфере 0, 1, `kMsg1Len - 1` и `kMsg1Len + 1` байт возвращает
`BadMessage` и ничего не пишет в выходной буфер.

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `ctest --test-dir build -R noise --output-on-failure`
Expected: FAIL — двух кейсов нет.

- [ ] **Step 3: Закрыть тест в `core`**

Правка `core/src/noise.cpp`, если проверки длины там не было.

- [ ] **Step 4: Прогнать тесты**

Run: `ctest --test-dir build -R noise --output-on-failure`
Expected: PASS.

- [ ] **Step 5: Научить сервер бинарным кадрам**

`app_server.cpp:459` сегодня отвергает всё, кроме `HTTPD_WS_TYPE_TEXT`. Принимать и
`HTTPD_WS_TYPE_BINARY`; отвечать бинарным там, где кадр запечатан (`f.type` на 243 и 274).

- [ ] **Step 6: Вставить рукопожатие перед `hello`**

В состояние клиента (`app_server.cpp:46-47`) добавить `core::noise::Session` и
`bool sealed`. Первый бинарный кадр нового клиента — сообщение 1: `read_message`, сверка
`peer_static()` со списком, `write_message` в ответ. Дальше каждый входящий кадр
проходит `open()` до разбора JSON, каждый исходящий — `seal()` после сериализации.
Текстовый кадр от клиента принимается **только** при `set_legacy_token_allowed(true)`;
иначе соединение закрывается с `!unsupported`. Таймаут рукопожатия — тот же
`kHelloTimeoutMs`.

- [ ] **Step 7: Собрать прошивку**

Run: `cd firmware/brain-s3 && pio run -e brain-s3-n16r8`
Expected: SUCCESS, 0 предупреждений.

- [ ] **Step 8: Коммит**

```bash
git add firmware/brain-s3/main/app_server.cpp firmware/brain-s3/main/app_server.hpp \
        core/src/noise.cpp core/test/test_noise.cpp
git commit -m "brain: the app socket speaks Noise; the token path is a console-gated escape"
```

---

### Task 6: Канальная личность хаба и ключи в NVS; первый ключ приходит из настройки

**Files:**
- Modify: `firmware/brain-s3/main/main.cpp:5477-5500` (рядом с `persist_webtoken`), `core/include/core/app_requests.hpp`, `core/include/core/ble_onboarding.hpp`, `core/include/core/app_protocol.hpp`
- Test: `core/test/test_app_requests.cpp`, `core/test/test_ble_onboarding.cpp`

**Interfaces:**
- Consumes: `core::DeviceKeys` (Task 4), `core::crypto::x25519_keypair` (Task 1).
- Produces: NVS-ключи `hubkey` (канальная пара хаба, спец. §5.1) и `devkeys` (список);
  `core::app::device_revoke_parse(...)` и `device_approve_parse(...)` по образцу соседних
  разборщиков в `app_requests.hpp`; поле `key` (64 hex-символа) в `setup.apply` и в
  BLE-характеристике `apply`; поле `hub_key` (64 hex-символа) в `HubInfo` — в `welcome`,
  в ответе на `setup.apply` и в BLE-характеристике `info`.

Канальная пара создаётся **один раз при первой загрузке** и после этого не меняется:
её публичная половина — это то, с чем телефон начинает рукопожатие (в IK инициатор обязан
знать статический ключ отвечающего заранее). Поэтому её надо отдать телефону ровно там,
где он впервые встречает хаб: в режиме настройки (точка доступа и BLE) и в `welcome` для
тех, кто уже внутри.

- [ ] **Step 1: Написать падающий тест**

- `core/test/test_app_requests.cpp`: `device.revoke` с правильным ключом разбирается;
  не-hex, 63 символа, 65 символов и отсутствующий аргумент дают `bad_args`.
- `core/test/test_ble_onboarding.cpp`: `apply` с полем `key` разбирается; `apply` без
  `key` разбирается по-прежнему (старое приложение ещё умеет настраивать хаб);
  `info` несёт `hub_key` из 64 hex-символов.
- `core/test/test_app_protocol.cpp`: `welcome carries the hub's channel key`.

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `ctest --test-dir build -R "app_requests|ble_onboarding|app_protocol" --output-on-failure`
Expected: FAIL.

- [ ] **Step 3: Реализовать разбор и хранение**

Разборщики и поля в `core/`; в `main.cpp` — `persist_device_keys()` /
`restore_device_keys()` рядом с нынешними `persist_*`, буфер считать от
`DeviceKeys::save`, плюс `hub_identity()`: читает пару из NVS, а если её нет — создаёт
`crypto::x25519_keypair`, сохраняет и логирует, что дом получил новую канальную личность
(после такого всем телефонам придётся знакомиться заново — это событие, а не мелочь).
Пара отдаётся серверу через `appsrv::set_identity` (Task 5). `setup.apply` с полем `key`
кладёт ключ телефона в таблицу как первый допущенный.

- [ ] **Step 4: Прогнать тесты**

Run: `ctest --test-dir build --output-on-failure`
Expected: PASS, всё.

- [ ] **Step 5: Консольная команда `devices`**

`devices` — список (имя, отпечаток, когда виден); `devices revoke <отпечаток|имя>`;
`devices legacy on|off` — та самая лазейка из спец. §12, громкая в логе.

- [ ] **Step 6: Собрать прошивку**

Run: `cd firmware/brain-s3 && pio run -e brain-s3-n16r8`
Expected: SUCCESS.

- [ ] **Step 7: Коммит**

```bash
git add core/include/core/app_requests.hpp core/include/core/ble_onboarding.hpp \
        core/include/core/app_protocol.hpp core/test/test_app_requests.cpp \
        core/test/test_ble_onboarding.cpp core/test/test_app_protocol.cpp \
        firmware/brain-s3/main/main.cpp
git commit -m "brain: the hub's channel key and the list of devices live in NVS"
```

---

### Task 7: Отзыв устройства по протоколу

**Files:**
- Modify: `firmware/brain-s3/main/main.cpp` (обработка `req`), `core/include/core/app_protocol.hpp` (секция снимка), `core/test/test_app_protocol.cpp`
- Test: `app/tools/hub-check.ts`

**Interfaces:**
- Consumes: Task 6.
- Produces: секция `devices` в снимке (`[{name, fingerprint, kind, last_seen, current}]`,
  `current` — то устройство, которое спрашивает); операции `device.revoke {fingerprint}` и
  `device.list`.

- [ ] **Step 1: Написать падающий тест**

- `core/test/test_app_protocol.cpp`: `a snapshot carries the allowed devices` — секция
  кодируется, `current` стоит ровно у спрашивающего.
- **Review Focus 4:** `core/test/test_device_keys.cpp`:
  `revoking the key of the live session is allowed and reported` — `remove()` на ключе,
  который прямо сейчас в сессии, проходит, и вызывающий узнаёт об этом из возвращаемого
  значения, чтобы закрыть сокет. Проверка самого закрытия — в `hub-check` (Step 5).

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `ctest --test-dir build -R "app_protocol|device_keys" --output-on-failure`
Expected: FAIL.

- [ ] **Step 3: Реализовать**

Кодирование секции в `app_protocol.hpp`; в `main.cpp` — обработка `device.revoke`,
сохранение в NVS, структурный пересчёт отпечатка (как у имён и комнат — **иначе клиенты
не увидят изменения**, та же ловушка, что была с иконкой группы), и закрытие живого
сокета отозванного устройства.

- [ ] **Step 4: Прогнать тесты**

Run: `ctest --test-dir build --output-on-failure`
Expected: PASS.

- [ ] **Step 5: Проверка на живом хабе**

Добавить в `app/tools/hub-check.ts` две проверки: отзыв второго устройства виден всем
клиентам в снимке; **отзыв самого себя закрывает собственный сокет**.
Run: `cd app && npm run hub-check -- --mutate`
Expected: все проверки зелёные, включая две новые.

- [ ] **Step 6: Коммит**

```bash
git add core/include/core/app_protocol.hpp core/test/test_app_protocol.cpp \
        core/test/test_device_keys.cpp firmware/brain-s3/main/main.cpp app/tools/hub-check.ts
git commit -m "hub: list and revoke the devices allowed into the home"
```

---

### Task 8: Ключ устройства в приложении

**Files:**
- Create: `app/src/devicekey.ts`, `app/src/devicekey.web.ts`, `app/test/devicekey.test.ts`
- Modify: `app/package.json`

**Interfaces:**
- Produces: `export async function deviceKey(): Promise<{ priv: Uint8Array; pub: Uint8Array }>` —
  читает из хранилища, а если ключа нет, создаёт и сохраняет; `export async function
  forgetDeviceKey(): Promise<void>`; `export function fingerprint(pub: Uint8Array): string` —
  зеркало `core::DeviceKeys::fingerprint`.

- [ ] **Step 1: Написать падающий тест**

`app/test/devicekey.test.ts`:
- `the first call makes a key and the second returns the same one`
- `the key is stored so it cannot leave the device` — проверяется переданный
  `expo-secure-store` параметр `keychainAccessible: WHEN_PASSCODE_SET_THIS_DEVICE_ONLY`
  (решение заказчика, спец. §11).
- `the fingerprint matches the hub's` — тот же публичный ключ даёт ту же строку, что
  в векторе из `core/test/test_device_keys.cpp`.

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `cd app && npx vitest run test/devicekey.test.ts`
Expected: FAIL — модуль не найден.

- [ ] **Step 3: Добавить зависимости и реализовать**

`npm i @noble/curves @noble/ciphers` (обе без зависимостей, работают в RN и в браузере).
`devicekey.ts` — `expo-secure-store`; `devicekey.web.ts` — IndexedDB, и там запись в
списке хаба помечается как `kind: 'browser'` (спец. §12: привязки к устройству в браузере
не добиться, и обещать её не надо).

- [ ] **Step 4: Прогнать тесты**

Run: `cd app && npx vitest run test/devicekey.test.ts && npx tsc --noEmit`
Expected: PASS, tsc чистый.

- [ ] **Step 5: Коммит**

```bash
git add app/src/devicekey.ts app/src/devicekey.web.ts app/test/devicekey.test.ts \
        app/package.json app/package-lock.json
git commit -m "app: a device key that stays on the device"
```

---

### Task 9: Приложение говорит Noise

**Files:**
- Create: `app/src/protocol/noise.ts`, `app/test/noise.test.ts`
- Modify: `app/src/protocol/client.ts:19-32,203-210,412-416`

**Interfaces:**
- Consumes: Task 8 (`deviceKey`), те же векторы, что и Task 2.
- Produces: `export class NoiseSession` с
  `writeMessage1(hubStatic: Uint8Array): Uint8Array`,
  `readMessage2(msg: Uint8Array): void`,
  `seal(plain: Uint8Array): Uint8Array`, `open(sealed: Uint8Array): Uint8Array`,
  геттером `done`.
  `SocketLike` расширяется: `send(data: string | Uint8Array): void`, а `onmessage`
  получает `{ data: string | ArrayBuffer }`.

- [ ] **Step 1: Написать падающий тест**

`app/test/noise.test.ts`:
- `the handshake reproduces the published IK vectors` — те же векторы, что в Task 2,
  байт в байт.
- `what the app seals, the published vector opens` — транспортные кадры совпадают.
- **Review Focus 5 (сторона приложения):** `a second handshake on the same session is
  refused` — повторный `writeMessage1` бросает, а не начинает молча новую сессию.

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `cd app && npx vitest run test/noise.test.ts`
Expected: FAIL.

- [ ] **Step 3: Реализовать `NoiseSession`**

`x25519` из `@noble/curves`, `gcm` из `@noble/ciphers/aes`, SHA-256 из `@noble/hashes`.
Та же схема, что в `core/src/noise.cpp`.

- [ ] **Step 4: Включить в `HubClient`**

Статический ключ хаба (`hub_key` из Task 6) приложение хранит рядом с отпечатком
сертификата в настройках подключения; впервые получает из ответа на `setup.apply` или из
BLE-характеристики `info`. Ключа нет — удалённое и локальное подключение **отклоняется с
объяснением** («хаб не настроен на этом телефоне»), а не идёт по токену.
`HubClient` после `open` сокета шлёт сообщение 1, ждёт сообщение 2, и только потом свой
`hello` — уже запечатанным. Поле `token` в `hello` больше не отправляется.

- [ ] **Step 5: Прогнать тесты**

Run: `cd app && npx vitest run && npx tsc --noEmit`
Expected: PASS всё, tsc чистый.

- [ ] **Step 6: Коммит**

```bash
git add app/src/protocol/noise.ts app/test/noise.test.ts app/src/protocol/client.ts
git commit -m "app: Noise handshake over the hub socket"
```

---

### Task 10: Очередь заявок — как войти с нового телефона

**Files:**
- Modify: `firmware/brain-s3/main/app_server.cpp`, `firmware/brain-s3/main/main.cpp`, `core/include/core/app_requests.hpp`
- Test: `core/test/test_app_requests.cpp`, `app/tools/hub-check.ts`

**Interfaces:**
- Consumes: Tasks 5–7.
- Produces: операция `device.approve {fingerprint, name}`; событие `device_pending
  {fingerprint, kind}`; в снимке — `pending` рядом с `devices`.

Правила из спец. §5.3: рукопожатие с неизвестным ключом **завершается**, но клиент сидит
в состоянии «в очереди» (ни снимка, ни событий, ни команд — как нынешний `setup_only`),
обычного слота из трёх **не занимает**, очередь на одну запись, окно 10 минут, живёт
только в памяти.

- [ ] **Step 1: Написать падающий тест**

- `core/test/test_app_requests.cpp`: `device.approve` разбирается; отпечаток не из
  очереди даёт `not_found`; имя проверяется теми же правилами, что `name.set`.
- **Review Focus 5:** `core/test/test_device_keys.cpp`:
  `a pending request does not take one of the three slots` — модель слотов проверяется
  отдельно от сокетов: три допущенных плюс одна заявка — законное состояние, вторая
  заявка вытесняет первую, а не четвёртого клиента.

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `ctest --test-dir build -R "app_requests|device_keys" --output-on-failure`
Expected: FAIL.

- [ ] **Step 3: Реализовать**

В сервере — состояние `pending` у клиента и собственный потолок; в главном цикле —
`device.approve`, запись в таблицу, сохранение в NVS, структурный пересчёт отпечатка и
перевод ждущего клиента в обычные.

- [ ] **Step 4: Прогнать тесты**

Run: `ctest --test-dir build --output-on-failure`
Expected: PASS.

- [ ] **Step 5: Проверка на живом хабе**

`hub-check`: неизвестный ключ попадает в очередь и **не** получает снимка; после
`device.approve` тот же ключ подключается как обычный клиент.
Run: `cd app && npm run hub-check -- --mutate`
Expected: зелёные.

- [ ] **Step 6: Коммит**

```bash
git add core/include/core/app_requests.hpp core/test/test_app_requests.cpp \
        core/test/test_device_keys.cpp firmware/brain-s3/main/app_server.cpp \
        firmware/brain-s3/main/main.cpp app/tools/hub-check.ts
git commit -m "hub: a new phone asks to be let in, an allowed one lets it"
```

---

### Task 11: Экраны — кто пущен в дом

**Files:**
- Modify: `app/src/ui/HubScreen.tsx`, `app/src/model/health.ts`
- Create: `app/src/model/devices-allowed.ts`, `app/test/ui-allowed-devices.test.tsx`

**Interfaces:**
- Consumes: Tasks 7, 9, 10.
- Produces: `allowedRows(snapshot)` — строки для карточки: имя, отпечаток четырьмя
  группами, «последний раз виден», пометка «это устройство» и пометка «вкладка браузера».

- [ ] **Step 1: Написать падающий тест**

`app/test/ui-allowed-devices.test.tsx`:
- `the card lists the allowed devices and marks this one`
- `revoking another device asks once and then sends device.revoke`
- `revoking this device warns that it will sign itself out` — текст предупреждения
  отличается от обычного.
- `a pending request shows its fingerprint and lets it in`
- `a browser entry is shown as less protected` (спец. §12)

- [ ] **Step 2: Прогнать и убедиться, что падает**

Run: `cd app && npx vitest run test/ui-allowed-devices.test.tsx`
Expected: FAIL.

- [ ] **Step 3: Реализовать**

Карточка на вкладке Hub рядом с Access, в языке макета (`docs/design/keystone.css`,
радиусы и кегли из `app/src/ui/theme.tsx`). Удаление — двойным тапом, как у остальных
опасных действий в приложении.

- [ ] **Step 4: Прогнать тесты**

Run: `cd app && npx vitest run && npx tsc --noEmit`
Expected: PASS, tsc чистый.

- [ ] **Step 5: Коммит**

```bash
git add app/src/ui/HubScreen.tsx app/src/model/devices-allowed.ts \
        app/test/ui-allowed-devices.test.tsx
git commit -m "app: the list of devices allowed into the home, with revoke"
```

---

### Task 12: Сквозная проверка на железе и документация

**Files:**
- Modify: `docs/app-protocol.md`, `docs/relay-security.md`, `CLAUDE.md` (запись в Status), `docs/overview.md` (числа тестов)

- [ ] **Step 1: Прогнать всё**

Run: `ctest --test-dir build --output-on-failure && cd app && npx vitest run && npx tsc --noEmit`
Expected: всё зелёное.

- [ ] **Step 2: Проверить на живом хабе**

Прошить N16R8, затем по порядку: настройка нового телефона кладёт его ключ в список;
второй телефон встаёт в очередь и входит после одобрения; отзыв второго телефона
обрывает его сессию, а первый продолжает работать; **перезагрузка хаба список переживает**;
`devices legacy on` возвращает токен, `off` снова его запрещает.
Run: `cd app && npm run hub-check -- --mutate`

- [ ] **Step 3: Обновить документацию**

`docs/app-protocol.md` — новый слой под протоколом, операции `device.*`, секция `devices`
в снимке. `docs/relay-security.md` — отметить, что закрыто, а что ждёт частей 2–4.
`CLAUDE.md` — запись в Status: что сделано, что проверено **на железе**, а что нет.
`scripts/test-counts.sh --write` — иначе CI свалится на устаревших числах.

- [ ] **Step 4: Коммит**

```bash
git add docs/app-protocol.md docs/relay-security.md CLAUDE.md docs/overview.md
git commit -m "docs: the app socket is end-to-end encrypted and devices are revocable"
```

---

## Что этот план НЕ делает

Части 2–4 модели B, каждая отдельным планом: бинарные кадры и регистрация с подписью
коробки на релее; аккаунты, SQLite и присвоение дома; режим аккаунта в приложении и
перенос Noise в туннель. До них удалённый доступ продолжает работать **как сегодня** —
через токен и с релеем, который видит трафик. Спецификация §9 этого и требует: ломать
живой дом выкаткой нельзя, а отказ хаба от незапечатанных кадров в туннеле (§11) приходит
вместе с частью 2, когда туннелю есть чем их запечатать.
