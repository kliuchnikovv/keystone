# Задание: довести добавление Matter-устройства до конца (CASE-сессия)

## Контекст в двух абзацах

Добавление Matter-устройства в хаб **почти работает**: приложение отправляет
`matter.commission`, мозг передаёт payload сопроцессору, тот переключается в
образ комиссионера, BLE-скан находит датчик, PASE проходит, устройство получает
NOC и **вступает в Thread-сеть**. Приложение получает живые состояния
(`scanning` → `commissioning` → `done`/`failed`) за секунды.

Остался **один** шаг: `FindOperationalForStayActive` — CASE-сессия (операционное
соединение по Thread). Она падает мгновенно с `CHIP_ERROR_NO_CONNECTION`
(`0x03`), и приложение показывает «adding the device failed».

**Задача — починить этот шаг**, чтобы устройство добавлялось полностью и хаб мог
читать с него состояние (температуру и т. п.).

Подробности разбора: [docs/matter-backlog.md](matter-backlog.md) § «The last step
of the commissioning: the CASE session» и
[docs/commissioner-swap.md](commissioner-swap.md) § «Ловушки №9–№16».
Состояние проекта — [../CLAUDE.md](../CLAUDE.md) § Status.

## Что уже сделано (не переделывать)

В рабочем дереве **незакоммичены** семь исправлений, найденных на железе. Их
надо **закоммитить**, а не переписать:

| где | что |
|---|---|
| `firmware/brain-s3/main/main.cpp` | `MatterResult` от серверного образа отправляется под `chip_id = 0x03`; локальный `Scanning` пушится сразу |
| `firmware/thread-c6/main/main.cpp` | тот же `chip_id` + `boot_id` псевдо-чипа; ответ на `QUERY` для 0x03 → `commissioner::republish()` |
| `firmware/thread-c6/main/commissioner.cpp` | `Op::kPaseFailed` — отчёт о провале PASE наконец доходит до мозга |
| `firmware/thread-c6/main/commissioner_mode.cpp` | **`mode_start()` поднимает CHIP-стек сам** (`MemoryInit` + `InitChipStack` + `StartEventLoopTask`) — без этого BLE не инициализируется |
| `firmware/thread-c6/main/image_slots.cpp` | `go_home()` при неизвестном `home_slot` идёт в другой слот |
| `scripts/matter-patches.py` | конец окна BLE-скана сообщается делегату; лог рекламы поднят на INFO; `thread-c6 --commissioner` добавлен в `CTRL_APPS` |
| `libhubproto/` | `kChipIdZigbee/kChipIdThread/kChipIdMatter`, `kMatterBootId`; 6 хост-тестов на контракт |

**Проверено на железе** (IKEA TIMMERFLOTTE, QR `MT:M7GA1CEK01FILB5PV00`):
`Device Discriminator match` → `PASE session establishment success` →
`AttestationVerification` ✓ → `GenerateNOCChain` ✓ → `SendNOC` ✓ →
`ThreadNetworkSetup` ✓ → `ThreadNetworkEnable` ✓, и датчик в сети
(`children=1`).

## Диагноз (проверен, не гипотеза)

CHIP ищет operational-адрес узла **не** через Thread-SRP, а через **обычный mDNS
в домене `.local`**:

```
Resolver_ImplMinimalMdns.cpp:
  <node-id>._matter._tcp.local      (kOperationalServiceName + kLocalDomain)
```

`kLocalDomain` = `.local` — это LAN-mDNS, а не mesh-SRP.

Запись устройства в `.local` появляется только если её опубликовал **SRP-сервер**,
а SRP-сервер в Thread — это **Border Router** (он же держит OMR-домен).

Отсюда две проблемы:

### Проблема A: в образе комиссионера нет ни SRP-сервера, ни Wi-Fi

`CONFIG_OPENTHREAD_BORDER_ROUTER=n` и Wi-Fi вырезаны ⇒ SRP-сервера в сети нет,
устройство не публикует себя, и резолвить нечем.

Проверено на стенде — в образе комиссионера у чипа только mesh-local и
link-local, SRP/OMR-адреса нет:

```
ot netif:         2 address(es)
  fe80:0:0:0:80c2:8eb:ada9:4032
  fda6:447:3582:7fd3:e25f:ee52:da1b:abf0
```

### Проблема B: даже в серверном образе BR не отражает SRP-записи в LAN

Проверено multicast-запросом из LAN: `keystone-br._meshcop._tcp.local` от
`192.168.0.201` (наш BR) **ответа не даёт**, `_matter._tcp.local` аксессуара и
датчика в LAN нет. При этом на чипе всё поднимается:

```
thread-c6: mDNS is up
thread-c6: mDNS hostname is 'keystone-br'
thread-c6: Border Router is up (SRP server + DNS-SD + border routing)
E OPENTHREAD: Failed to send RS 1/3 - Failed
W OPENTHREAD: Failed to send ND6 message
```

**Проблема B — фундаментальная: без отражения SRP→LAN комиссионер не найдёт
устройство, что бы ему ни дали.** Её надо чинить первой.

Что известно:
- mDNS поднимается и hostname ставится (`mDNS is up`, `mDNS hostname is
  'keystone-br'`), второй `mdns_init()` (из `esp_matter::start()` →
  `ESP32DnssdImpl.cpp:138`) не падает — `mdns_init()` идемпотентен;
- BR поднимается со SRP-сервером (`Border Router is up (SRP server + DNS-SD +
  border routing)`);
- **но** `_meshcop`/`_matter._tcp` в LAN не появляются, и BR не отвечает на
  multicast-mDNS-запрос;
- в логе BR: `Failed to send RS 1/3 - Failed`, `Failed to send ND6 message` —
  то есть Router Solicitation в backbone не уходит, и префиксы сети в LAN
  не предлагаются.

**Куда смотреть в первую очередь:**
1. почему RS не уходит (`wait_backbone_ipv6()` — есть ли IPv6 на Wi-Fi в момент
   старта BR; `thread-c6/main/main.cpp:814-850`);
2. публикует ли OpenThread SRP-сервер записи **устройств** (а не только
   `_meshcop`): в Thread-SRP запись регистрирует **сам узел** (SRP-клиент
   устройства), и она появляется только после `ThreadNetworkEnable`;
3. отражает ли OpenThread SRP-сервер записи в mDNS на Wi-Fi (это отдельный
   механизм — `esp-mdns` должен получить их от OT через DNS-SD; в
   `main.cpp:658-690` описано, как это задумано).

**Проверка на стенде (после каждой правки):** устройство должно отвечать на
`<node-id>._matter._tcp.local` из LAN — скрипт в разделе «Стенд».

## Варианты решения (в порядке предпочтения)

1. **Починить отражение SRP→LAN в BR** (проблема B). Без этого остальное
   бессмысленно: комиссионер всё равно не найдёт устройство. Точка отказа — в
   логе BR (`Failed to send RS 1/3`, `Failed to send ND6 message`) и в том, что
   BR не отвечает на multicast-mDNS-запрос из LAN.
2. **Резолвить адрес через Thread-SRP напрямую**: `CONFIG_OPENTHREAD_SRP_CLIENT=y`
   в образе комиссионера (сейчас `n`) + SRP-сервер в сети. Но SRP-сервер — это
   BR, а он в момент комиссионинга выключен ⇒ нужен **внешний** BR либо
   оставить BR включённым.
3. **Передать operational-адрес заранее** (требует патча esp-matter):
   `pairing_ble_thread()` принимает только PIN и дискриминатор — адреса не
   берёт. Можно взять адрес из SRP-базы BR (она в доме есть) и передать
   комиссионеру по UART от мозга, а CHIP'у — через `PeerAddress::UDP(...)`
   (как это уже сделано для Wi-Fi-варианта в `pairing_code`).

**Оговорка по месту:** вариант 2 и 3 меняют формат между мозгом и
сопроцессором ⇒ по SPEC §4 и правилам репозитория это **изменение протокола**,
которое надо провести аккуратно (хост-тесты на обе стороны).

## Стенд

Три платы, `./scripts/flash-all.sh --list`:

| порт | чип | MAC | что на нём |
|---|---|---|---|
| `/dev/ttyACM0` | ESP32-S3 | `c4:9e:7e:3b:48:c0` | мозг |
| `/dev/ttyACM1` | ESP32-C6 | `ac:eb:e6:da:d2:c4` | Zigbee |
| `/dev/ttyACM2` | ESP32-C6 | `ac:eb:e6:da:fc:08` | thread-c6 (Matter) |

На thread-c6: слот `0x20000` — серверный образ, слот `0x200000` — образ
комиссионера. Оба уже записаны свежими сборками.

Токен хаба: `790b8a58cedbe846dfd918283027de97` (восстановлен в NVS мозга;
выпускается консольной командой `webtoken <token>`).

Стенд-инструменты, которые стоит использовать:

- `scripts/kcon.py` — консоль платы. **Открытие USB-порта перезагружает чип**
  (`rst:0x15`), поэтому лог читать нужно аккуратно.
- `scripts/matter-build.sh thread-c6 [--commissioner]` — сборка в Docker-образе
  `espressif/esp-matter:release-v1.6_idf_v5.5.5`. На этой машине 4 ГБ RAM ⇒
  **одна** задача сборки, ~20 мин.
- `scripts/matter-patches.py` — патчи исходников esp-matter; **идемпотентны**,
  применяются к `/opt/espressif/esp-matter` **внутри контейнера** (то есть
  каждый `docker run` начинается с чистых исходников).
- `app/tools/matter-commission.ts` — прогон `matter.commission` по протоколу
  приложения: `npm run matter-commission -- --url wss://192.168.0.33:8443/ws
  --token <token> --payload <hex>`.

Проверка, что CHIP нашёл устройство (в образе комиссионера):

```bash
python3 - <<'PY'
import socket, time
q = b'\x00\x00\x00\x00\x00\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00\x00\x00'
for p in '00414B5300000001._matter._tcp.local'.split('.'):
    q += bytes([len(p)]) + p.encode()
q += b'\x00\x00\x0c\x00\x04'
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.settimeout(2)
try: s.bind(('', 5353))
except Exception: pass
s.sendto(q, ('224.0.0.251', 5353))
t0 = time.time()
while time.time() - t0 < 4:
    try: data, addr = s.recvfrom(4096)
    except socket.timeout: break
    print(addr[0], data[:60].hex())
PY
```

Устройство должно ответить **до того, как комиссионер сядет за CASE**.

**Про сон устройства.** TIMMERFLOTTE — `sleepy` child (`thread` показывает
`queued=0 sleepy`): он засыпает между обменами. Прямо после комиссионинга он
ещё в сети (`children=1`), но через минуту может выпасть (`children=0`) — это
нормально для sleepy-устройства, и **не** значит, что комиссионинг не удался.
Но для проверки SRP-записи это важно: **устройство должно быть разбужено** (или
только что вступило в сеть), иначе оно не зарегистрировало свою SRP-запись и
отвечать не будет. Проверять надо сразу после комиссионинга, а не «через
полчаса».

## Порядок работы

1. **Закоммитить** семь уже проверенных исправлений (см. таблицу выше) —
   отдельными коммитами, с сообщениями в стиле репозитория
   (`fix(...)`/`feat(...)`), и обновить `CLAUDE.md` § Status и
   `docs/overview.md` § «Тесты» (число хост-тестов уже 530).
2. **Починить проблему B** (отражение SRP→LAN) и проверить на стенде, что
   `<node-id>._matter._tcp.local` отвечает из LAN.
3. **Довести CASE до конца** одним из вариантов выше.
4. Проверить полный путь из приложения и убедиться, что:
   - приложение получает `state=done` (а не `failed`);
   - устройство появилось в списке устройств хаба и его атрибуты обновляются;
   - после попытки чип вернулся в серверный образ и мост Matter (Apple Home)
     поднялся (`Border Router is up`, `bridge up under aggregator endpoint 1`).

## Проверки перед сдачей

```bash
cmake --build build && ctest --test-dir build --output-on-failure   # хост
cd app && npm test && npm run typecheck                            # приложение
cd relay && go test ./... && go vet ./...                           # релей
./scripts/test-counts.sh --check                                    # числа в доках
```

Обе прошивки должны собираться без ошибок и влезать в свои слоты:
образ комиссионера — **≤ 1.875 МБ** (сейчас 1 638 832 Б = 0x1901b0, 17 %
свободно), серверный — тоже (сейчас 1 842 128 Б = 0x1c1bd0, 6 % свободно).

## Границы задачи

- **Не** трогать Zigbee-чип и мозг сверх необходимого.
- **Не** начинать с нуля то, что уже сделано и проверено (таблица выше).
- **Сначала** проблема B (отражение), **потом** CASE: иначе нечем проверить
  результат.
- Новые изменения esp-matter — только через `scripts/matter-patches.py`
  (идемпотентные патчи, каждый с объяснением в комментарии), иначе они
  потеряются при следующей сборке.
- Документацию (`docs/matter-backlog.md`, `docs/commissioner-swap.md`,
  `CLAUDE.md` § Status) обновлять по ходу, а не в конце.
