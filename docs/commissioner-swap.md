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

## Как это выглядит теперь (2026-12-05)

```
brain-s3    ядро, правила, веб-сервер, WAMR/плагины, маршрутизатор шины,
            зеркало Zigbee→Matter, брокер Thread-датасета.   БЕЗ CHIP.
            free heap 185 991 B, largest 77 824 B (было 12 911 / 7 680).
thread-c6   два образа, по одному на OTA-слот:
              A (серверный)  Thread BR + Matter-сервер + мост (Apple Home)
              B (комиссионер) CHIP-контроллер: BLE-комиссионинг, датасет
                              из СВОЕГО OpenThread, отчёт мозгу как чип 0x03
zigbee-c6   Zigbee-координатор (не тронут)
```

**Мозг больше не несёт Matter.** Он собирается обычным PlatformIO (без
Docker, 2 минуты вместо 15) — CHIP-кода в нём нет вообще, а плагины WAMR
живут постоянно.

**Своп уже был в железе:** `esp_ota_sink` пишет образ в неактивный слот,
делает `esp_ota_set_boot_partition()` и перезагружает. То есть переключение
сопроцессора на образ комиссионера — это уже существующая команда мозга:

```
ota thread http://<хост>/keystone_thread_c6.bin <sha256>
```

Серверный образ запоминает свой OTA-слот в NVS; комиссионерский по нему
возвращается (через 8 с после окончания попытки — чтобы отчёт о добавлении
успел дойти до приложения).

**Отладочный путь (без телефона):** на самом сопроцессоре есть команда
`pair <node_id> <passcode> <discriminator>` — цифры с наклейки датчика.

**Что осталось на будущее:** образ комиссионера должен лежать в самом хабе
(раздел в его таблице разделов), чтобы «добавить Matter-устройство» из
приложения не требовало HTTP-сервера. Пока образ берётся по URL.

### Где образ комиссионера не влезал — и как он теперь влезает (2026-12-05)

Образ комиссионера **не влезал** в OTA-слот C6 (1.875 МБ):

| | размер |
|---|---:|
| CHIP-контроллер со всеми кластерами | 2.66 МБ |
| после обрезки кластеров и отключения DataModelLogger | 2.19 МБ |
| **после снятия BR и Wi-Fi (см. ниже)** | **1.83 МБ** |
| слот ota_0 / ota_1 у C6 | 1.875 МБ |

Не хватало **0.16 МБ**. Решение — **убрать из образа комиссионера Border
Router вместе с Wi-Fi-backbone**; это и было предсказано в этом же файле
(«Комиссионеру не нужен Border Router… его драйверы (~0.8 МБ в карте)
выпадают из линковки»).

**Что именно сделано.**

1. `CONFIG_OPENTHREAD_BORDER_ROUTER=n` в `sdkconfig.defaults.commissioner` —
   снимает prebuilt-библиотеку `openthread_br` (SRP-сервер + DNS-SD-сервер +
   border routing) из линковки.
2. `main/CMakeLists.txt`: в комиссионерской сборке `esp_wifi` и `esp_coex`
   убраны из `REQUIRES` (в серверной — остаются).
3. `main.cpp`: весь Wi-Fi-backbone и BR обёрнуты в `#ifndef KS_COMMISSIONER` —
   `thread_bring_up_mdns()`, `thread_bring_up_border_router()`, `wifi_bringup_*`,
   `wait_backbone_ipv6()`, coex-арбитр, `kBrHostname`, глобалы `g_wifi_*`/
   `g_br_started`, и `esp_openthread_set_backbone_netif()`.
   **Thread-роль и SLAAC остаются в обоих образах** — комиссионер обязан быть
   узлом сети, иначе CASE до устройства не дойдёт.
4. `CONFIG_LWIP_HOOK_IP6_INPUT_DEFAULT=y` в `sdkconfig.defaults.commissioner` —
   **это была вторая, неожиданная стена.** Хук `lwip_hook_ip6_input`
   реализует BR-клей (он пропускает IPv6-пакет с backbone в mesh); без BR
   реализации нет, и линковка падает с `undefined reference to
   lwip_hook_ip6_input`. Комиссионер берёт слабую реализацию самого lwIP:
   для узла это правильно (пакеты, которые ему нужны, приходят по «ot»-netif'у).

**Итог (проверено сборкой в Docker-образе `esp-matter:release-v1.6_idf_v5.5.5`
и на железе):**

| | до | после |
|---|---:|---:|
| образ комиссионера | 2 189 936 Б (**не влезал**) | **1 625 008 Б** |
| свободно в слоте | −223 856 Б | **+341 072 Б (17 %)** |

**Ловушка на будущее: `CONFIG_ESP_WIFI_ENABLED` нельзя выключить из
`sdkconfig.defaults`.** В IDF 5.5 это *скрытый* символ Kconfig (`bool` без
prompt), у него нет значения `n` — по умолчанию `y` на любом SoC с Wi-Fi.
Wi-Fi уходит из образа не этим флагом, а тем, что компонент `esp_wifi` не
попал в `REQUIRES` (линкер выкидывает его сам). Одно «забыть убрать
`esp_wifi` из REQUIRES» — и образ снова на 0.3 МБ больше.

**Что НЕ сломано.** Apple Home (мост, `matter_bridge.cpp`) живёт в
**серверном** образе, и там BR остаётся. Серверный образ пересобран и
проверен: `CONFIG_OPENTHREAD_BORDER_ROUTER=y`, `libopenthread_br.a` (42 КБ) и
`espressif__mdns` (58 КБ) на месте, Wi-Fi-стек на месте,
`CONFIG_LWIP_HOOK_IP6_INPUT_CUSTOM=y` (хук даёт BR-клей) — то есть BR-путь
цел. Образ сервера: **1 845 296 Б**, свободно 126 160 Б (6 %) — влезает.

**Побочная находка: серверный образ был сломан ещё до этой работы.**
`commissioner_mode.cpp` стоял в общем списке исходников (`KS_SRCS`) и включал
`esp_matter_controller_client.h` — а CHIP-контроллер линкуется только в
образ комиссионера. То есть серверный образ **не собирался** с тех пор, как
появился второй образ (коммит `65b2b8b`, 05.12.2026); последняя его успешная
сборка была 17.11.2026. Никто этого не заметил, потому что образ сервера с
тех пор не пересобирали.

**Как починено:** файл разделён на две части.

- `image_slots.cpp` / `.hpp` — работа со слотами OTA (текущий слот, «домашний»
  слот, переключение, перезагрузка). **В обоих образах:** сервер пишет
  заметку о своём слоте, комиссионер её читает и возвращается.
- `commissioner_mode.cpp` — только клей CHIP-контроллера (поднять
  контроллер, отдать датасет, отчёт о прогрессе, уход домой). **Только образ
  комиссионера:** там, где контроллер есть.

Побочный плюс: `image_slots.cpp` ничего не знает ни про Matter, ни про CHIP,
ни про Wi-Fi — это просто номер слота.

**Побочная находка.** WAMR (`wamr` + `wasm_host`) в образе комиссионера
**не нужен** (плагины живут в мозге), но он и **не стоит ничего**: IDF
собирает все компоненты из `EXTRA_COMPONENT_DIRS`, а линкер выкидывает
неиспользуемые — в финальном образе WAMR нет (проверено `scripts/flash-breakdown.py`).
Это только лишние минуты сборки.

**Не сделано / не проверено на железе:**
- **сам комиссионинг до конца не доведён**: BLE-скан запускается
  («commissioning node 4660 … started»), но IKEA TIMMERFLOTTE в этот момент
  не рекламировал BLE (ему нужен физический сброс кнопкой) — цепочка
  PASE → NOC → CASE не проверена на новом образе;
- **сам своп образов через мозга не проверен**: `ota thread` у мозга ходит
  только по HTTPS (см. ловушки ниже), поэтому на стенде образ заливался по
  USB прямо в слот, а otadata писалась руками; рабочий путь — `esp_ota_sink`
  на самом чипе, он не тронут;
- **`Failed to advertise operational node: 3`** — безобидная ошибка (в образе
  нет mDNS), но она означает, что CHIP не публикует себя в DNS-SD. Для
  комиссионера это не нужно, но если понадобится — придётся вернуть mDNS
  (это ~58 КБ).

### Проверка на железе (2026-12-06) — и две стены, которые нашлись только там

Образы прошиты на плату (C6 `ac:eb:e6:da:fc:08`, порт `/dev/ttyACM2`).
Серверный образ заработал сразу: BR поднялся, мост восстановил 20
bridged-эндпоинтов из NVS, «filling the identities of 20 bridged endpoint(s)»
(идентичности UniqueID/NodeLabel — то самое, из-за чего устройства возвращаются
в «Default Room»). Heap: free 126 612 B, largest 108 544 B.

С комиссионером вышло **две стены, которых не видно ни в сборке, ни в
размере образа** — обе лечатся одной строкой конфига, но без железа их не
найти.

**Стена 1: без цикла событий OpenThread не поднимается.**
`esp_netif_init()` и `esp_event_loop_create_default()` стояли внутри
`wifi_bringup_init()` — а эта функция есть только в серверном образе. Без
цикла событий OpenThread не может отправить ни одного своего события:

```
E OPENTHREAD: register_openthread_event_handlers(251): OpenThread start event register failed
E esp_netif_lwip: Post-attach callback of driver failed with 259
E OT_STATE: Failed to post dataset changed event
E OT_STATE: Failed to post OpenThread got ip6 address event
```

Роль Thread так и не доходит до «лидера», а CHIP-контроллер не инициализуется.
**Лечится:** `esp_netif_init()` и `esp_event_loop_create_default()` вынесены
в общий старт (перед `thread_start()`) — они нужны обоим образам.

**Стена 2: CHIP-контроллер хочет Wi-Fi, даже когда он не нужен.**
Connectivity Manager выбирает транспорт по `chip_enable_wifi`, который
esp-matter выводит из `CONFIG_ENABLE_WIFI_STATION` — а он по умолчанию `y`.
С выключенным Wi-Fi CHIP спрашивает у платформы «включена ли станция?» и
получает `ESP_ERR_WIFI_NOT_INIT`:

```
E chip[DL]: esp_wifi_get_mode() failed: ESP_ERR_WIFI_NOT_INIT
E chip[DL]: Connectivity Manager initialization failed: 5003001
E MatterController: init(92): Failed to initialize DeviceControllerFactory
```

**Лечится:** `CONFIG_ENABLE_WIFI_STATION=n` в оверлее комиссионера — CHIP
идёт по Thread (`CONFIG_ENABLE_MATTER_OVER_THREAD=y` уже включён), а Wi-Fi в
этом образе не нужен вовсе. **Побочный выигрыш: образ похудел на 250 КБ** —
Wi-Fi-транспорт из CHIP ушёл вместе с настройкой:

| | до | после |
|---|---:|---:|
| образ комиссионера | 1 874 496 Б | **1 625 008 Б** |
| свободно в слоте | 92 928 Б (5 %) | **341 072 Б (17 %)** |

### Что показал стенд (2026-12-06, железо)

Оба образа на плате (C6 `ac:eb:e6:da:fc:08`), NVS не стирался ни разу.

**Серверный образ** (`boot: Loaded app from partition at offset 0x20000`):
```
I thread-c6: Border Router is up (SRP server + DNS-SD + border routing)
I matter_accessory: aggregator endpoint id=1
I matter_accessory: Matter accessory up
I matter_bridge: filling the identities of 20 bridged endpoint(s)
I matter_bridge: endpoint 2: the unique id (0x0012) is 1:0100
I matter_bridge: bridge up under aggregator endpoint 1
heap: free 183 772 B, lowest since boot 183 768 B, largest block 167 936 B
```
20 bridged-эндпоинтов восстановлены из NVS, **UniqueID записан** (значит
Apple Home узнаёт устройства после перезагрузки и не заносит их в «Default
Room»).

**Образ комиссионера** (`boot: Loaded app from partition at offset 0x200000`):
```
I matter_paa: PAA trust store installed (3 roots: IKEA PAA G1 + the two Chip-Test ones)
I chip[FP]: NOC chain validation successful
I chip[CTL]: Joined the fabric at index 1. Fabric ID is 0x0000000000000001
I cmsr-mode: the Matter commissioner is up (node 112233, fabric 1)
I thread-c6: the Thread network is f3bc70d87aae6127 (channel 26, 109 bytes of dataset)
I OPENTHREAD: Role detached -> leader
I OT_STATE: netif up
heap: free 121 320 B, lowest since boot 111 148 B, largest block 98 304 B
```
Ни Wi-Fi, ни BR, ни mDNS — и CHIP-контроллер живой. Сеть `keystone-home`,
датасет и fabric те же (то есть комиссионер вошёл в **нашу** ткань, а не в
новую).

**Комиссионинг по BLE запускается** (`pair 4660 39441506 569` на консоли):
```
I matter_bridge: commissioning: passcode + discriminator
I cmsr-mode: commissioning: state=1 code=0 entity=0x0000
commissioning node 4660 (passcode 39441506, discriminator 569) started
```
Мозг при этом видит **псевдо-чип 0x03** (`chip 0x03 (matter): seen`) — то
есть отчёт о комиссионинге доходит по UART. Само устройство (IKEA
TIMMERFLOTTE) в этот момент не рекламировало BLE — ему нужен физический
сброс кнопкой, поэтому цепочка PASE не проверена.

**Тот же путь через приложение — тоже работает.** Приложение шлёт
`matter.commission {kind: 2, payload}` (payload — 11 байт QR-кода), мозг
публикует `MatterPair` в chip 0x03, комиссионер поднимает BLE-скан, а
состояние возвращается в приложение push'ем `matter`:

```
# приложение (app protocol, wss)
matter.status -> {"state":"idle","entity":0,"code":"ok"}
matter.commission -> {"state":"started"}
push matter: {"type":"matter","state":"scanning","entity":0,"code":"ok"}

# чип (образ комиссионера)
I cmsr-mode: the commissioning started (kind 2, 11 bytes)
I matter_bridge: commissioning: QR payload
I matter_bridge: matter: scanning (ok), entity 0x0000
I chip[CTL]: Commission called for node ID 0x00414B5300000001
```

Для стенда добавлен инструмент `app/tools/matter-commission.ts`
(`npm run matter-commission -- --url wss://… --token … --payload <hex>`) —
он шлёт команду и печатает ответ хаба и push'и `matter`.

**Ловушка стенда: не трогай токен хаба.** `webtoken <token>` меняет секрет,
которым телефон подключается, и прежнее значение не читается командой без
аргументов — но оно остаётся в NVS (старая запись на другой странице), и его
можно вернуть: дамп NVS покажет и старый, и новый (ключ `webtoken` в
`keystone`). Для стенда правильнее выпустить отдельный токен и не выключать
TLS (`webplain off` — по умолчанию).

**Ошибки, которые остаются и которые безобидны:** `Failed to advertise
operational node: 3` — CHIP не может опубликовать себя в DNS-SD, потому что
mDNS в этом образе нет. Для комиссионера это не важно: он не должен быть
виден в сети, он сам ходит к устройству.

**Замечено попутно:** heap серверного образа **183 772 B** (largest
167 936 B) — на 57 КБ больше, чем у старого (ноябрьского) образа: тот был
собран с другими настройками. Для плагинов мозга это не важно (мозг —
отдельный чип), но цифру стоит знать.

### Ловушки стенда

**Отладочный доступ по сети в комиссионере пропадает.**
Для отладки есть только `pair <node_id> <passcode> <discriminator>` по
USB-консоли — по сети в образе комиссионера не достучаться.

**`esp-ota` через HTTP у мозга не работает.**
`ota_job.cpp` прикладывает `crt_bundle_attach`, а ESP-IDF при этом **всегда**
поднимает TLS-транспорт — даже для `http://` (`esp_http_client.c`: при
`crt_bundle_attach != NULL` создаётся `esp_transport_ssl_init()`). То есть
мозг умеет качать образ только по HTTPS, и сертификат должен быть в его
bundle. Для стенда это обходится: образ можно залить по USB прямо в слот.

**`ota` от мозга рвёт связь с хабом.**
Мозг раз в несколько минут перезагружается, когда к нему подключаются по
USB (`rst:0x15 (USB_UART_CHIP_RESET)` — USB-Serial/JTAG сбрасывает S3 при
смене DTR/RTS). Каждая такая перезагрузка убивает начатую `ota`-задачу
(«no update run since boot»). Обход: держать порт открытым и писать в него
через `serial` с `dsrdtr=False` — тогда DTR не дёргается и мозг не
перезагружается.

**Про сам стенд (`firmware/commissioner-c6`):** он работает без Wi-Fi, и в
его GN-args стоит `chip_enable_wifi = true` — то есть CHIP там собран с
Wi-Fi-транспортом, просто приложение его не использует. Расхождение с нашим
образом было неочевидным.

**Проверено, что работает:** сборка комиссионера проходит, CHIP-патчи
применены (иначе не компилируется), кластеры обрезаются, образ влезает в слот.

**Где именно разница (важно для следующего шага).** Тот же комиссионер без
OpenThread (тестовый стенд `firmware/commissioner-c6`) — **1.62 МБ** и
влезает в слот. С OpenThread — **2.19 МБ**: разница ≈ 0.42 МБ — это
OpenThread плюс то, что с ним приходит.

Отсюда два рычага, и они разные по цене:

1. **Комиссионеру не нужен Border Router.** Ему нужна лишь Thread-сеть, в
   которой он сам будет обычным узлом, чтобы достучаться до устройства по
   CASE. Border Router (SRP + DNS-SD + border routing) нужен серверному
   образу — там он даёт доступ в интернет. Если в образе комиссионера
   поднять OpenThread **без BR** (`thread_bring_up_border_router()` под
   `#ifndef KS_COMMISSIONER`), то Wi-Fi как backbone может не понадобиться
   вовсе, и его драйверы (~0.8 МБ в карте) выпадают из линковки.
2. **Если Wi-Fi нужен и в комиссионере** (например, для отладочного доступа
   по сети) — тогда придётся резать CHIP-контроллер: `esp_matter_controller`
   занимает 851 КБ, и там есть команды (cluster/write/subscribe/commissioning
   window), которые комиссионеру не нужны.

**Оговорка:** PASE и выдача NOC сети не требуют — датасет берётся из NVS
(его туда кладёт `thread_save_dataset`), а вот **CASE** (операционная сессия
с устройством после комиссионинга) идёт по Thread — значит, узлом Thread
комиссионер быть обязан, и OpenThread из образа убрать нельзя, можно только
облегчить (без BR).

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
| **Border Router + Wi-Fi-backbone**            | **✓**    | **—**          |
| **WAMR + плагины**                            | **✓**    | **—**          |
| **CHIP-контроллер + attestation + matter-bridge (chip 0x03)** | **—** | **✓**          |
| Matter-**сервер** (для Apple Home)            | — (на thread-c6) | — (на thread-c6) |

Matter-сервер — то, что даёт Apple Home видеть bridged-эндпоинты — **живёт на
thread-c6**, этот документ про него не меняет ничего. Фабрика Matter хранится
на том же thread-c6 и в его NVS. Так что для Apple Home swap A↔B невидим: его
аксессуар — thread-c6, а не S3.

**BR — только в образе A.** Он нужен мосту: SRP-сервер и DNS-SD делают
аксессуар видимым в LAN (телефон в Apple Home находит его по mDNS), а border
routing — это маршрут между mesh'ем и backbone'ом. Комиссионеру это не нужно:
он обычный узел Thread. Подробности и цифры — в разделе «Где образ
комиссионера не влезал» выше.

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
