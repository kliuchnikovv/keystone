# Hardware wiring — three-board hub

The full hub is three ESP32s soldered together: one brain and two 802.15.4
radio co-processors. Each radio is a separate chip because one 802.15.4 radio
can only run one stack at a time (SPEC §10) — so Zigbee and Thread each get
their own C6.

```
                    ┌──────────────┐
                    │  S3 (brain)  │
                    │  UART0=USB   │
                    │  console     │
                    └───┬──────┬───┘
             UART1  ┌───┘      └───┐  UART2
             GPIO7/6│              │  GPIO8/9
                    ▼              ▼
             ┌──────────┐   ┌──────────┐
             │  C6 #1   │   │  C6 #2   │
             │  Zigbee  │   │  Thread  │
             │ coordinator│  │ br. router│
             │ chip 0x01│   │ chip 0x02│
             └──────────┘   └──────────┘
```

Everyone shares one 5V bus (from S3's USB) and one GND.

## Pin map

### Power (one bus, S3 is the source)

| Signal | S3 pin  | C6 #1 pin | C6 #2 pin |
|--------|---------|-----------|-----------|
| 5V     | 5V (VBUS)| 5V       | 5V        |
| GND    | GND     | GND       | GND       |

Each C6 has its own 3.3V LDO on-board; do **not** feed 3V3 across boards.

### UART 1 — brain ↔ Zigbee C6 (chip 0x01)

| S3         | direction | C6 #1      |
|------------|-----------|------------|
| GPIO7 (TX1)| →         | GPIO4 (RX) |
| GPIO6 (RX1)| ←         | GPIO5 (TX) |

### UART 2 — brain ↔ Thread C6 (chip 0x02)

| S3         | direction | C6 #2      |
|------------|-----------|------------|
| GPIO8 (TX2)| →         | GPIO4 (RX) |
| GPIO9 (RX2)| ←         | GPIO5 (TX) |

### Hardware reset lines — brain → C6 `RST` (`EN`)

Direct wires (no external transistors required):

| S3                   | direction        | Target           |
|----------------------|------------------|------------------|
| GPIO10 (open-drain)  | → (active-LOW)   | C6 #1 `RST` / `EN` |
| GPIO11 (open-drain)  | → (active-LOW)   | C6 #2 `RST` / `EN` |

How it works (`firmware/brain-s3/main/chip_reset.hpp` + `core::ChipResetPolicy`):
- Both S3 pins are configured as `GPIO_MODE_OUTPUT_OD` with internal pull-ups/pull-downs
  disabled, idling at level `1` (**high-Z**). Each C6's own pull-up keeps `RST` high,
  and pressing the physical reset button on a C6 never shorts the S3 pin.
- When a C6 goes silent for 40 s (or never speaks within 45 s of brain boot), the brain
  pulls its `RST` line LOW for 100 ms, then backs off (1 min → 3 min → 10 min → 30 min,
  up to 5 consecutive attempts). Resets are blocked while OTA is running.
- Manual trigger from console: `chip_reset zigbee` / `chip_reset thread`.
- **Flashing caveat (direct wire without a MOSFET):** if S3 is completely unpowered
  while a C6 is powered via its own USB, S3's GPIO ESD clamp diode pulls the C6's `RST`
  line low and holds it in reset. Keep S3 powered (e.g. via the shared 5V bus / powered
  USB hub) or unplug the reset jumper while flashing a C6 standalone. If you later add
  an N-MOSFET (e.g. 2N7000/BSS138) per line on a soldered rev, pass `active_high=true`
  to `reset_lines.add(...)`.

C6-side pins are identical on both boards (GPIO4/5), so the firmware constants
`kUartTxGpio=5, kUartRxGpio=4` are the same in `firmware/zigbee-c6` and
`firmware/thread-c6`. The two UARTs differ only on the S3 side.

## Power budget

Peak current, worst case:
- S3 (WiFi TX active): ~150 mA
- C6 #1 (Zigbee TX): ~120 mA
- C6 #2 (Thread + WiFi coexist): ~350 mA

Sum ≈ **~620 mA peak**, average lower. A plain USB-A 500 mA host may sag under
peaks and reboot the S3. Prefer:
- a powered USB hub, **or**
- a USB-C wall adapter (900 mA+), **or**
- external 5V PSU into S3's 5V pin (then don't plug S3 into USB at the same time).

Recommended local decoupling on each C6's 5V input: 100 µF electrolytic +
100 nF ceramic (a spare 5V pin on the DevKitC is fine — all 5V pins are one
net). Mind polarity: **+** to 5V, **−** (stripe side, shorter lead) to GND. A
25 V part is well within margin on the 5 V bus.

In addition, put one bulk cap of **470–1000 µF** where 5V enters the board from
S3. The local 100 µF caps hold up each C6 under its own TX bursts; this bank
holds up the whole bus when C6 #2 (Thread + WiFi) switches on in a rush, which
is the worst single step. Caps smooth sag but do not add current — if the
source is a 500 mA USB-A host, fix the source first.

## Flashing after soldering

Each C6 keeps its own USB and can still be flashed individually. But when a C6
is powered from S3's 5V bus, plugging in its USB adds a second 5V source — the
DevKitC-1 usually has diodes but not always. Safe recipe:

- **To flash a C6:** unplug S3's USB (so its 5V bus goes down), plug USB into
  the target C6, run `idf.py -p <port> flash`. Then reverse.
- **Alternative** (nicer): put all three boards on a powered USB hub with
  independent USB lines and flash any of them without re-plugging.

## 2.4 GHz coexistence (SPEC §10)

Three 2.4 GHz radios in one box demand deliberate channel and antenna
placement:

- **Zigbee** (C6 #1): pick one and pin it in the coordinator config
  (currently channel 17).
- **Thread** (C6 #2): pick a channel **far from Zigbee** — good candidates are
  15 or 25 (each is 3+ channels away from 17).
- **WiFi** (S3, for Matter): fix the AP channel to 1, 6, or 11. WiFi channels
  overlap 802.15.4 channels; the standard pairing that avoids the worst
  collisions is WiFi ch 1 + Zigbee ch 25/26, or WiFi ch 11 + Zigbee ch 15.
  Adjust once you pick a Thread channel.

Antennas should be separated by at least 5–10 cm, and the two C6 antennas
should not be parallel-close (co-planar) if possible.
