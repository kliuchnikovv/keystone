# Commissioner on a C6 — the brain stops carrying CHIP

**Статус**: эксперимент (Stage 0 пройден, Stage 1 в работе).
**Цель**: вернуть WAMR-плагины в N16R8-сборку мозга, не отказываясь от того,
что хаб сам комиссионит Matter-устройства.
**Срок жизни**: пока живут F2/F3 — см.
[docs/matter-backlog.md](matter-backlog.md) §10.

## Итог разведки (2026-12-04)

Изначально план был «два образа в двух OTA-слотах мозга, swap по запросу»
(раздел «Swap двух образов» ниже — он остаётся запасным вариантом). Но перед
тем как писать код, был поставлен дешёвый эксперимент: **поместится ли
комиссионер на ESP32-C6 вообще**. Оказалось — да, и с запасом:

| точка | free | largest contiguous |
|---|---:|---:|
| app_main entry | 230 604 Б | 204 800 Б |
| после `esp_matter::start` | 157 212 Б | 139 264 Б |
| **после `setup_commissioner`** | **113 068 Б** | **94 208 Б** |

Для сравнения, brain-s3 (N16R8, 8 МБ PSRAM) после `controller up`: 115 847 Б
free, но **largest всего 55 296 Б**. C6 выигрывает по непрерывности, потому
что не тащит на себе таблицы хаба. Весь RAM C6 — 244 КБ, PSRAM нет.

**Отсюда главное следствие:** если комиссионер живёт на C6-сопроцессоре, то
мозг **вообще не линкует CHIP** ⇒ WAMR и плагины живут в мозге постоянно,
**своп образов не нужен**, и приложение **не теряет связь с хабом** во время
комиссионинга (рвётся только связь Apple Home с мостом, пока C6 перезагружается).

## Проблема, ради которой всё затевалось

На `brain-s3 N16R8 + Matter` CHIP-контроллер занимает ~660 КБ флеша и, после
выноса `.bss` в PSRAM (`EXT_RAM_BSS_ATTR`), всё равно съедает ~36 КБ внутренней
DRAM. Оставшийся largest-block 7–8 КБ **на грани** TLS-handshake и обрывается,
если на хабе запущен WAMR-движок (ещё ~9 КБ тары + ~10 КБ фрагментации). См.
живые цифры:
`memory/plugin-runtime-blocks-tls-on-n16r8-matter.md`.

Варианты ответа: (а) отказаться от плагинов в этом билде (сделано флагом
`KS_NO_PLUGINS=1`); (б) подождать F3 (Linux-мозг); (в) **перенести комиссионер
на сопроцессор** — этот документ.

## Stage 1: BLE на C6 (2026-12-04)

Образ с BLE: **1.61 МБ** (BLE стоит ~370 КБ флеша), в слоте 1.875 МБ свободно
18 %. RAM:

| точка | free | largest |
|---|---:|---:|
| Stage 0 (без BLE), controller up | 113 068 Б | 94 208 Б |
| **Stage 1 (с BLE), во время скана** | **37 052 Б** | **22 016 Б** |

BLE-контроллер забирает ~73 КБ кучи и **съедает непрерывность**: 94 КБ → 22 КБ.
Это и есть та стена, на которую убивается brain-s3 (там BLE-контроллер просит
~30 КБ подряд, а largest падает до 7 КБ из-за WAMR).

Чип при этом **стабилен**: 60+ циклов heartbeat без единого падения, heap
колеблется 37 052 ↔ 40 096 Б, lowest-ever 36 916 Б.

### Ловушка, которую пришлось закрыть: «скан запускается только один раз»

CHIP не вызывает `OnPairingComplete`, если устройство так и не подключилось:
`RendezvousCleanup` выходит рано, делегат остаётся зарегистрированным — и
**следующая попытка молча не делает ничего** (в логе нет ни `NimBLE: GAP
procedure initiated`, ни ошибки; просто тишина). На brain-s3 это выглядело как
«There is already a pairing process» (esp_err 259), здесь — тише.

Лечится так же, как на мозге: перед каждой попыткой `StopPairing(node_id)` +
`RegisterPairingDelegate(nullptr)` (в `main.cpp` это `abort_pairing_locked()`).

### Ловушка №2: setup code пришлось проверять отдельно

PASE на C6 доходит до PAKE2 и падает:

```
E chip[SC]: Failed to verify peer's MAC. This can happen when setup code is incorrect.
E chip[SC]: Failed during PASE session setup: ac   ← CHIP_ERROR_INVALID_PASE_PARAMETER
```

Соблазн: «значит, PIN не тот». Проверка показала, что PIN — **тот самый**:

- наклейка датчика: `0379-862-4074` — это валидный manual code Matter 1.4
  (проверочная цифра Верхоффа сходится);
- CHIP 1.4 раскладывает manual code как `1 + 5 + 4` цифры + проверочная:
  passcode = 14 младших бит chunk2 | 13 бит chunk3 << 14 = **39441506**
  (тот же, что работал на brain-s3 07.11), поле дискриминатора = 2;
- это поле — **старший ниббл 12-битного short discriminator**, а младший байт
  берётся из рекламы: `39 02` → 0x0239 = 569, и 569 >> 8 = 2. Наклейка и
  реклама согласованы;
- **устройство приняло наш `PBKDFParamRequest`** (ответило `PBKDFParamResponse`,
  а не ошибкой) — а CHIP-схема сверяет присланную соль со своей и отвечает
  ошибкой при несовпадении. Значит, соль (дискриминатор + passcode) совпала.

Все параметры — те же, что в успешном прогоне на мозге: node 4660, fabric 1,
node комиссионера 112233, дискриминатор 569, passcode 39441506.

**⇒ Расходиться может только общий секрет**, то есть вывод
PBKDF2-HMAC-SHA256. Первое подозрение — аппаратный SHA-ускоритель C6 (на S3
свой). Поэтому в образ добавлен самотест при загрузке: SHA-256("abc") и
PBKDF2("password","salt",1000) против эталонов, посчитанных на хосте.

### Что ещё пригодится знать про рукопожатие

- **Реклама датчика** разбирается так:
  `16 f6 ff | 00 | 39 02 | 7c 11 | 05 80 01` — service data UUID 0xFFF6,
  байт «commissioning» (не окно), discriminator 0x0239, vendor 0x117C (IKEA),
  3 байта hint.
- **Повторные попытки CHIP переиспользуют PBKDF** предыдущей попытки: в логе
  может не быть `PBKDFParamRequest`, хотя попытка была новой. Смотреть надо
  на `PASE_Pake1`, а не на наличие PBKDF.
- **Attestation-цепочка**: PAA IKEA запечён в образ (`matter_paa.cpp`), DCL
  не используется.

### Ловушка №3: чинить надо не «крипто», а конфиг BLE

Крипто на C6 **исправна** — самотест в `main.cpp` проверяет SHA-256, PBKDF2 и
HMAC против эталонов с хоста, и всё зелёное. Значит, общий секрет считается
верно, и падать может не он, а то, что пришло по BLE.

Единственное содержательное расхождение между рабочей сборкой (brain-s3) и
нашей было в BLE-конфиге:

```
CONFIG_BT_LE_FEAT_LL_EXT_ADV:  brain-s3 = n   |  commissioner-c6 = y
```

(второе расхождение — `CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL` — законное:
на C6 нет PSRAM.)

Extended advertising меняет раскладку памяти контроллера; с ним на C6
рукопожатие доходит до PAKE2 и падает на сверке MAC, тогда как тот же датчик,
тот же код и тот же build CHIP на S3 проходят целиком. Поэтому EXT_ADV
выключен — как в оверлее мозга.

Побочный вывод: если когда-нибудь понадобится enhanced commissioning
(реклама 0xFFF1), сначала надо проверить, что он не ломает legacy-путь
данных на этом чипе.

### Как отличить «устройство» от «комиссионера»

Полезный приём: **тот же комиссионинг на brain-s3** (`matter_pair_thread 4660
39441506 569`) — контрольный прогон. Если он проходит, а C6 нет, то дело в
C6-сборке, а не в датчике и не в setup code.

### Итог Stage 1: комиссионер на C6 работает (2026-12-04)

С софтовым P-256 (`CONFIG_MBEDTLS_HARDWARE_ECC=n`) цепочка комиссионинга на
голом ESP32-C6 проходит целиком:

```
PASE session establishment success
ReadCommissioningInfo ✓  SendPAICertificateRequest ✓  SendDACCertificateRequest ✓
AttestationVerification ✓  AttestationRevocationCheck ✓
SendOpCertSigningRequest ✓  ValidateCSR ✓  GenerateNOCChain ✓
SendTrustedRootCert ✓  SendNOC ✓
Error on commissioning step 'ThreadNetworkSetup': CHIP:0x000000AC   ← ожидаемо
```

Остановка на `ThreadNetworkSetup` — **ровно там, где и должна быть**: датасет
Thread намеренно не передаётся (это Stage 2), и устройство отвергает пустую
сеть. На brain-s3 было то же самое.

RAM в момент рукопожатия: **free 31 560 Б, largest 14 592 Б** (lowest-ever
21 944 Б) — впритык, но устойчиво.

**Главный вывод по крипто:** на ESP32-C6 **аппаратный P-256 считает неверно**
(`MBEDTLS_HARDWARE_ECC=y` по умолчанию). Симптом обманчив: PASE доходит до
PAKE2 и падает с «Failed to verify peer's MAC. This can happen when setup code
is incorrect» — а setup code как раз верный. Отличие от рабочего S3 — одна
возможность SoC (у S3 ECC-ускорителя нет, P-256 всегда софтовый).

**Это бьёт и по thread-c6**: там Matter-сервер, который считает CASE-сессии на
том же ускорителе. Тот же известный-ответ тест (2G и 3G) надо прогнать на
thread-c6 — это может объяснить часть CASE-проблем прошлых экспериментов F2.

### Ловушка №4: своя консольная задача убивала чип

Задача, читающая USB-консоль через `std::fgets(stdin)`, не влезает в 3 КБ
стека: чип падал каждые 7 секунд с «Stack protection fault» в задаче
`cmsr_console`. Софтовый P-256 ещё и требует стек побольше — задаче
комиссионинга понадобилось 12 КБ.

## Идея одной фразой

Два образа в двух OTA-слотах, swap через `esp_ota_set_boot_partition()` +
reboot. Образ A — живой (без CHIP, с плагинами), образ B — комиссионер
(с CHIP, без плагинов). Приложение не видит разрыва.

## Что в каком образе

| Компонент                                     | A (live) | B (commission) |
|-----------------------------------------------|:--------:|:--------------:|
| app-протокол (wss, websocket-сервер, токен)   | ✓        | ✓              |
| Реестр, правила, расписания, сцены, desired   | ✓        | ✓              |
| UART ↔ zigbee-c6, UART ↔ thread-c6            | ✓        | ✓              |
| Сцены, timers, OTA дочерних чипов             | ✓        | ✓              |
| mDNS, SNTP, релей                             | ✓        | (не нужен)     |
| **WAMR + плагины**                            | **✓**    | **—**          |
| **CHIP-контроллер + attestation + matter-bridge (chip 0x03)** | **—** | **✓**          |
| Matter-**сервер** (для Apple Home)            | — (на thread-c6) | — (на thread-c6) |

Matter-сервер — то, что даёт Apple Home видеть bridged-эндпоинты — **живёт на
thread-c6**, этот документ про него не меняет ничего. Фабрика Matter хранится
на том же thread-c6 и в его NVS. Так что для Apple Home swap A↔B невидим: его
аксессуар — thread-c6, а не S3.

### Ожидаемые размеры и запас

Текущая N16R8+Matter сборка — 2.0 МБ (slot 4 МБ, свободно 51 %).

- B (commission) — та же сборка минус WAMR (`KS_NO_PLUGINS=1`): −11 КБ флеша,
  +~13 КБ внутренней DRAM. Образ ~2.0 МБ.
- A (live) — текущая сборка минус CHIP-контроллер, attestation-trust-store,
  matter_bridge.cpp, matter_paa.cpp: ~−660 КБ флеша, ~+36 КБ внутренней DRAM
  (тара) + возврат к largest-block ~22 КБ. Образ ~1.3 МБ.

Оба укладываются в текущие слоты с большим запасом.

## Жизненный цикл добавления устройства

```
┌────────┐   commission.start      ┌────────┐
│ app    │ ─────────────────────►  │ brain  │   image = A (live)
└────────┘                         └────┬───┘
                                        │ 1. reply "switching", схоронить
                                        │    NVS boot_mode=commissioner
                                        │ 2. выждать 200 мс (чтобы ответ ушёл)
                                        │ 3. esp_ota_set_boot_partition(B)
                                        │ 4. esp_restart()
                                        ▼
                                   ┌────────┐
                                   │ bootloader → image B (commissioner) │
                                   └────┬───┘
                                        │ 5. поднять wss (тот же токен/cert)
                                        │ 6. прочитать boot_mode=commissioner
                                        │ 7. welcome { ..., "mode": "commissioner",
                                        │                     "commission_deadline_ms": ... }
                                        │ 8. ждать device → CHIP commission
                                        ▼
┌────────┐   matter {...joined, entity 0x0309}
│ app    │ ◄─────────────────────  │ brain  │
└────────┘                         └────┬───┘
                                        │ 9. выждать user confirm / таймаут
                                        │    cancel / успех
                                        │ 10. схоронить NVS boot_mode=live
                                        │ 11. esp_ota_set_boot_partition(A)
                                        │ 12. esp_restart()
                                        ▼
                                   ┌────────┐
                                   │ bootloader → image A (live) │
                                   └────┬───┘
                                        │ 13. welcome { ..., "mode": "live" }
                                        │ 14. matter_bridge на thread-c6 уже
                                        │     знает новое устройство (его
                                        │     фабрика там же)
                                        ▼
┌────────┐   snapshot: новый entity 0x0309
│ app    │ ◄─────────────────────  │ brain  │
└────────┘                         └────────┘
```

Suppressed-разрыв: из приложения два reboot-окна (A→B и B→A) выглядят как
обычные reconnect-попытки, но клиент **знает контекст** (см. ниже) и **не
показывает** «hub offline», а показывает дружелюбный прогресс.

### Границы
- В комиссионере может висеть больше одного устройства: после первого можно
  либо переключиться обратно, либо продолжить (во время окна).
- Таймаут B: 5 мин по умолчанию (как Matter `OpenCommissioningWindow`) — если
  пользователь ничего не делает, swap обратно без вопросов.
- Матерь всё, что хаб слышит от zigbee-c6 и thread-c6 во время B: STATE
  накапливается в чипах, по возврату в A реестр восстановится через стандартный
  QUERY-цикл RadioCoordinator. Автоматизации пропустят ~30 с жизни.

## Приложение: как не показывать разрыв

Сегодняшний `HomeState` помечает картинку `stale` при обрыве и вешает баннер
«Reconnecting after a drop». Для swap нужна **явная фаза** и подавление
обычного баннера.

### Состояние (клиент)

```ts
// app/src/model/commission.ts  (новый)
type CommissionPhase =
  | 'idle'
  | 'switching-to-commissioner'    // reboot A → B, ждём wss
  | 'waiting-for-device'           // B поднят, окно открыто
  | 'adding'                       // CHIP ведёт PASE/CASE
  | 'switching-back'               // reboot B → A, ждём wss
  | 'failed'                       // таймаут/отказ, с текстом причины
```

`HomeState` дополняется полем `commission: { phase, deadline?, device?, reason? }`.

### Правила UI

1. Любое соединение-падение, пока `commission.phase !== 'idle'`, НЕ показывает
   стандартный баннер «Reconnecting after a drop». Вместо него — карточка
   «Adding a device» с объяснением текущей фазы:
   - `switching-to-commissioner`: «Opening the commissioning window…» + счётчик
     «≈20 s». Иконка — крутилка.
   - `waiting-for-device`: «Looking for a new Matter device near you.» + полоса
     времени окна (например, 5 мин).
   - `adding`: «Adding ‹device name›…» (имя приходит в `matter`-событии, пока
     нет — «a Matter device»).
   - `switching-back`: «Finishing up…» + счётчик «≈20 s».
2. Если во время любой из фаз клиент не получает `welcome` дольше, чем
   `max_switch_ms = 45 s` → показать «failed» с кнопкой «Try again».
3. Фаза сохраняется **и в hub-ответе** (`welcome.mode`, `welcome.commission?`),
   чтобы холодный запуск приложения во время swap увидел ту же картинку, а не
   «hub offline».
4. По команде отмены (`commission.cancel`) мозг делает тот же swap B→A, но с
   пометкой «cancelled»; приложение показывает `failed` с причиной `user`.

### Контракт `commission.*`

```ts
// request
{ op: "commission.start", kind: "matter-ble" | "matter-code", payload?: bytes }
// → immediate ok, no result value

{ op: "commission.cancel" }
// → immediate ok

// welcome
{ ...,
  mode: "live" | "commissioner",
  commission?: {
    phase: "waiting-for-device" | "adding",
    deadline: 1733270400,     // unix ms, когда CHIP закроет окно
    device?: { name, kind }
  }
}

// push events
{ type: "commission", phase: "switching-to-commissioner" }
{ type: "commission", phase: "waiting-for-device", deadline: 1733270400 }
{ type: "commission", phase: "adding", device: { name, kind } }
{ type: "commission", phase: "switching-back" }
{ type: "commission", phase: "failed", reason: "timeout" | "user" | "attestation" | ... }
{ type: "commission", phase: "idle", entity: 0x0309 }   // успех
```

Событие `phase: "switching-to-commissioner"` хаб шлёт **перед** reboot, чтобы
клиент начал фазу до того, как сокет упадёт. Остальное — уже из нового образа.

## NVS и persistent-состояния

Образ меняется, NVS **общий** (один раздел `nvs`, он в обоих билдах один и
тот же). Что в нём лежит и что происходит при swap:

| Ключ                       | Образ A пишет | Образ B пишет |
|----------------------------|:-------------:|:-------------:|
| Wi-Fi, токен, cert         | ✓             | ✓             |
| имена, комнаты             | ✓             | ✓             |
| правила, расписания, таймеры, сцены, desired | ✓ | (не нужен) |
| Matter fabric (CHIP's own namespaces) | (не читает) | ✓ |
| `boot_mode` (новый)        | ✓ (`live`)    | ✓ (`commissioner`) |

A в CHIP-ключи не лезет — они просто остаются нетронутыми. Если когда-нибудь
понадобится — есть `nvs_flash_erase_partition_iterator` под конкретный
namespace, но пока не нужно.

## Безопасность

- **Обе прошивки проходят `OtaConfirmGate`**: 30 с после загрузки, если мозг
  не подтвердит себя (поднялся wss, установилась связь с чипами), bootloader
  откатит слот. Это уже сделано в `firmware/brain-s3/main` для OTA — повторно
  использовать тот же путь.
- **Повторный swap при зависании**: если B не вернулся в A за `watchdog_ms`
  (3 × 60 с, с запасом над `OpenCommissioningWindow`), главный цикл B сам
  пишет `boot_mode=live` и свапается. Клиент увидит `failed` + `reason:
  "timeout"`.
- **NVS Matter fabric**: образ A его **не стирает** — swap не трогает
  закомиссированные устройства, они продолжают жить на thread-c6-стороне.
- **Токен и cert**: один общий, не перегенерируется — приложение продолжит
  считать хаб тем же.

## Этапы работы

1a. **Подготовить сборку.** Разделить `main.cpp` на общую часть и две точки
   входа через `#ifdef KEYSTONE_COMMISSIONER_ONLY`:
   - `matter_bridge.cpp`, `matter_paa.cpp`, `esp_matter::start()` — только
     под этим флагом.
   - WAMR и `wasm_host::*` — под `!KEYSTONE_COMMISSIONER_ONLY`.
   `scripts/matter-build.sh` получает пресеты `--n16r8 --live` (без
   контроллера) и `--n16r8 --commissioner` (без плагинов). Оба собираются.
   **Проверка**: два `.bin`-а, оба загружаются по USB, в каждом свой welcome
   `mode`. Heap в A вернулся к ~65 КБ free / ~22 КБ largest.

1b. **NVS `boot_mode` + ручной swap.** Консольная команда `swap <live|commission>`:
   пишет `boot_mode`, зовёт `esp_ota_set_boot_partition`, reboots. Без
   участия app. **Проверка**: `swap commission` → reboot в B, `swap live` →
   reboot в A. Оба раза `OtaConfirmGate` подтверждает.

2.  **App-протокол и UI.** `commission.start`/`.cancel`, события `commission`,
   поле `commission` в welcome. `HomeState.commission`, подавление обычного
   баннера, карточка «Adding a device». На mock-хабе вся машина фаз
   воспроизводима. **Проверка**: vitest на `commission.ts` + ui-тест
   карточки (фазы, таймаут, cancel); живьём — на браузерной web-сборке
   против мока.

3.  **Железо end-to-end.** Включить `commission.start` на реальном хабе:
   swap A→B, пройти цепочку комиссионинга IKEA-устройства, swap B→A. Клиент
   не должен ни разу показать обычный «hub offline». **Проверка**: добавить
   TIMMERFLOTTE из приложения, в его карточке — показания температуры/
   влажности/батареи.

4.  **OTA для двух образов.** Текущая OTA кладёт в inactive-слот. Мы же
   держим A и B одновременно → нужна сдвоенная OTA (сначала обновить
   inactive, swap, обновить теперь-inactive, swap обратно). Это **не** входит
   в этот документ: до тех пор обновление образов — через USB.

## Открытые вопросы

- **Перезагрузка внутри swap-окна приложением** (пользователь закрыл/перезапустил
  приложение, когда мозг в B). Клиент при переподключении читает
  `welcome.mode == "commissioner"` → восстанавливает фазу → UI продолжает.
- **Фабрика Matter: поведение A**. Образ A ни одного CHIP-API не зовёт, и к
  фабрике не лезет. Но фабрика живёт **на thread-c6**, а не в NVS мозга. Для
  thread-c6 swap совершенно прозрачен — у него нет повода перезагружаться.
- **Релей**. B не поднимает релей-клиент (одноразовая работа, 5 минут, зачем).
  Пользователь, подключённый через релей, увидит ту же фазу (события
  доставляются через wss, который B поднимает). Если релей-коннект нужен
  строго внутри B — добавим позже.
- **Многократное добавление без возврата в A**. UX-вопрос: после первого
  устройства закрыть окно или оставить? По умолчанию — закрыть и вернуться в
  A. Пользователь добавляет второе → новый swap. Накладные — 2×20 с, но код
  простой.

## Что НЕ в этом документе

- F2 (отдельный C6-комиссионер) и F3 (Linux-мозг) — живут в
  [matter-backlog.md §10](matter-backlog.md).
- Двойная OTA (одновременное обновление A и B через сеть).
- Переезд Matter-сервера **с** thread-c6 (сейчас он там, этого достаточно).
