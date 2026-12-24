# Brain backlog — what the brain still needs to become a real hub

State today (`main`): the brain (S3) runs `EntityRegistry` +
`RadioCoordinator` + `StateMachine` + `CommandDispatcher` + `RuleEngine` +
`ChipMonitor` + `Reconciler`/`DesiredState` on top of a `ChipRouter` that binds
UART1↔Zigbee C6 (chip 0x01) and UART2↔Thread C6 (chip 0x02), and adds Wi-Fi + SNTP,
timers, recurring schedules, scenes, entity names, and the app-protocol server (wss + token,
mDNS, [app-protocol.md](app-protocol.md)). Interactive console over USB-Serial-JTAG: `home`,
`get`, `on|off|toggle`, `in`, `at`, `timers`, `schedules`, `unschedule`, `cancel`, `scene`,
`rule`, `name`, `desired`, `chips`, `log`, `pair|unpair|identify`, `time`, `tz`, `wifi_*`,
`webtoken`, `webplain`, `heap`, `ota`. Brain cross-forwards DECLARE+STATE+COMMAND between
chips (Zigbee↔Matter), persists rules, schedules, timers, scenes, names and desired state in
NVS, and can OTA both C6s ([ota.md](ota.md)). Host test count: run `ctest --test-dir build`.
Resources on the live brain (`heap` console command, Wi-Fi up, both chips ready, app server
off): ~215 KB free internal heap (lowest since boot 212 KB, largest block 172 KB; ~153 KB with
three TLS clients); app 1.24 MB of a 1.9 MB OTA slot; 2 MB PSRAM present but not enabled.

That's a working single-user, single-radio-family dev hub. To be a real home
hub, the brain needs the following, ordered roughly by how much home wiring
they unlock.

## 1. Persistent, richer rule engine

Today: user-editable rules stored in NVS, each a single if-then (one trigger,
one predicate, one action). To make rules richer:

- ~~**Rule storage**~~ ✅ done: rules are data (`CmpOp` + operand), stored in NVS
  (`rules` blob), edited via the `rule` console command (`rule`, `rule add
  <entity> <attr> <op> <value> then <entity> <attr> <value>`, `rule del <n>`).
- ~~**Time window + extra condition + cool-down**~~ ✅ done (rules v2 in NVS, v1
  still loads): `rule add … then … [between HH:MM-HH:MM] [and <entity> <attr> <op>
  <value>] [cooldown <sec>]`. A constraint that needs the clock or a state that is
  not known yet (clock not synced, never reported) keeps the rule quiet. Still
  open: OR, more than one extra condition, several actions per rule.
- ~~**Recurring time-of-day actions**~~ ✅ done (`core::ScheduleTable`, NVS key
  `schedules`): `at 22:00 off plug1 [daily|weekdays|weekends|mon,tue,..]`,
  `schedules`, `unschedule <n>` (`at 2026-10-20 19:00 on plug1` runs once on that date and deletes itself); local time (see `tz`), once per day, caught up
  within 10 min of its time, last-fired day persisted. Open: conditions that
  combine a time window with a state — done by `between` + `and` — ~~sunrise / sunset~~
  ✅ done (see below), one-shot absolute times.
- ~~**Sunrise / sunset**~~ ✅ done: console `loc <lat> <lon>` (NVS `location`), `sun`, `at sunset+30 on plug1`,
  `rule add … between sunset 23:00`; app op `location.set`/`clear` and a Location card on the Hub tab;
  `core/sun.hpp` (NOAA algorithm, verified against `astral`) — details in app-protocol.md.
- ~~**Scenes**~~ ✅ done (`core::SceneTable`, NVS key `scenes`, up to 8 scenes of 8 actions):
  console `scene`, `scene add <name> <id> <attr> <value> …`, `scene <name>`, `scene del <name>`;
  app ops `scene.put/del/apply` (protocol doc §5). Applied as ordinary commands, so
  desired state sees them. Schedules, timers and rules can apply a scene (`at 22:00 scene night`,
  `in 60 scene night`, `rule add … then scene night`; the reference is the scene's stable id and a
  scene in use cannot be deleted). Still open: Zigbee Groups & Scenes (one radio frame for the
  whole group). Editing a scene is done in the app (it re-saves under the same name; the id is kept).
- Consider a small DSL (Berry/Lua) later, but not before we hit a wall with
  the in-code table (SPEC §7 already flags this as a later option).

### 1.1 «Ушёл из комнаты» (`last_seen`)

**Question:** can a rule ask "nobody has been in the hall for 15 minutes"? Today it
cannot. `occupied == false` only means "the sensor sees no one right now" — a PIR
reports the same thing when someone walks past, so the two are indistinguishable.

**Idea:** keep the timestamp of the last `occupied == true` per entity, and add a
derived attribute (e.g. `last_seen`, u32 seconds since the hub's epoch, or a bool
`empty_for_15min` refreshed by the brain). A rule then reads "the hall has been empty
for 15 minutes" as an ordinary condition.

**What it touches:** a new attribute id (`hubproto::attr`), a per-entity timestamp in
the brain, a way to age it out (the brain's clock may be unsynced — fall back to
uptime), and one more comparison kind or a periodically refreshed bool attribute.

**Why it is not folded into `occupied`:** changing the meaning of `occupied` would
break every existing rule and every Matter mirror (OccupancySensing models "right
now", not "for how long").

**Status:** open. The app-side phrasing ("Никого нет 15 минут") is deliberately **not**
promised until this exists — today it would be a lie. See
[automations.md §5.1](automations.md).

## 2. Time

Done (`91de2c2`): SNTP over WiFi (`pool.ntp.org`), console `time` (shows time,
`synced: yes/no`, tz, uptime) and `tz`; checked on the live brain (`synced: yes`,
tz UTC). Timers fall back to a monotonic tick before the first sync. Open: use
the wall clock inside rule conditions (§1), sunrise/sunset (needs a location).

## 3. WiFi

Needed for SNTP, for Matter's mDNS discovery, later for any web UI or push
notifications:

Done (`91de2c2`): STA connect; credentials from the gitignored `main/wifi_secrets.h`.
Done since: the network is **saved in NVS** (`wifi_join <ssid> [<password>]`, the app's
`wifi.set`; `wifi_forget`), and the built-in default is only the fallback for a blank device;
**exponential back-off** on reconnect (1 s … 30 s); a change of network is a **trial**: the new
credentials are kept only if the hub gets an address within 30 s, otherwise it goes back to the
old network (so a typo over the app cannot strand it); `wifi.scan` for a list; the hub reports
the network (SSID, RSSI, IP — never the password) in `welcome`/`hub`. Open:
- First-time setup of a blank device with no console: SoftAP + captive portal, or BLE, or a
  config file on SD (needs a setup secret: the app protocol needs a token that today is set on the console).
- Chip status in `chips`: also show WiFi RSSI, IP (the app's Hub tab shows them now).
- Passwords sit in NVS unencrypted, like the TLS key (flash encryption is a separate project).

## 4. Persistent state on the brain

The registry is rebuilt from co-processor DECLAREs on every boot, that's fine.
Rules, desired state, timers and entity names are persisted in NVS.

- ~~**Persistent timers**~~ ✅ done (`core::TimerTable` v2 stores the remaining
  delay, wall-clock deadlines supported; overdue timers older than 10 min are
  dropped on boot). Still open: a per-action `after_deadline` policy (see
  [../backlog.md](backlog.md#recovery-after-a-crash-or-reboot--desired-vs-actual-reconciliation)).
- ~~**Desired-state per attribute** + reconciler~~ ✅ done (`core::DesiredState`
  + `core::Reconciler`, NVS key `desired`, console `desired`).
- ~~**Entity names**~~ ✅ done (`core::EntityNames`, NVS key `ent_names`, console
  `name`, every command accepts `<id_or_name>`). ~~Room tag~~ ✅ done
  (`core::EntityRooms`, NVS key `ent_rooms`, `room.set`/`room.clear`, console
  `room`). Still open: favorite flag, icon.
- ~~**Persistent rule table**~~ ✅ done (§1).
- One combined NVS namespace `brain_state`, versioned, migrated on schema
  bumps.

## 5. Console v2

The current console is good enough for debug. For daily use it wants:

- ~~**Named entities**~~ ✅ done (see §4).
- **Tab completion** for entity names and rule ids.
- **`watch` command** — subscribe to STATE changes for one entity and print
  them until Ctrl-C, without turning on the global log firehose.
- **`log <tag> on|off`** — per-component log toggle (`log core`, `log
  dispatch`), not just the whole brain.
- **Non-destructive history** — the current REPL loses history across
  reboots; save last-N commands to NVS.

## 6. Chip health as first-class

We started this with `chips`. To finish:

- ~~**Heartbeat watchdog**~~ ✅ done (`core::ChipMonitor`): silent after 20 s, shown
  in `chips`, COMMANDs to a dead chip fail at once, silent chips are probed with
  QUERY, reboots and flapping (≥3 in 5 min) are logged.
- ~~**`self` entity per chip**~~ ✅ done, hardware-verified (commit `30f9da2`):
  device_type=chip (0x0A), entity_id = chip_id, attrs 0x70–0x75 (uptime, heap, boot_id, rx/tx frames, CRC errors); `chips` prints
  the telemetry. Still open: Matter diagnostic clusters, radio quality
  (RSSI/LQI). (Detail: [../backlog.md](backlog.md#chip-health-timeouts-and-recovery)).
- ~~**Hardware EN-reset lines**~~ ✅ done (`core::ChipResetPolicy` +
  `firmware/brain-s3/main/chip_reset.hpp`): `GPIO10` → Zigbee C6 `RST`,
  `GPIO11` → Thread C6 `RST` (direct wire, open-drain Hi-Z idle, 100 ms LOW
  pulse, exponential backoff + OTA guard + console `chip_reset`; see
  [hardware-wiring.md](hardware-wiring.md)).

## 7. Event history (and the recorder, Phase 7)

✅ **Structured events — done** (`core/event_log.hpp`, [app-protocol.md §5.1](app-protocol.md)). Every producer
(state machine, dispatcher, rules, schedules, timers, scenes, chip monitor, reconciler, pairing, boot) builds a typed
`Event` and hands it to an `EventSink`; the sink today is a 256-event RAM ring, served to the app as `history` and
printed by the console's `events [n]`. The `boot` event is the gap marker (the reset reason is in it), `chip` events
mark a co-processor going silent or restarting. Producers do not know about sinks, so more can be added to the fanout.

The ESP32-CAM recorder is **not required** for any of this: it is one more possible sink, nothing more. SPEC Phase 7
asks for "a simple event log on SD"; a sink on the brain's own flash (a rotating file in a small LittleFS partition)
or on an SD card on the brain would do as well, without a second board. Still open:

- **A persistent sink** — ✅ done: the history now outlives the boot. `core/event_store.hpp`
  (portable: a fixed-width codec + a bounded file) and a dedicated `events` partition on the
  brain's flash; the brain writes it in batches (once a minute and on `boot`) because a flash
  cell wears out after ~100 000 erases. Hardware-verified: after three reboots the flash holds
  four events with continuous sequence numbers. NVS was not an option — it is 24 KB and already
  holds the Wi-Fi credentials, the token, the names, the rules, the schedules, the scenes and the
  desired state. Still open: reading the old events in the app (the `history` request falls back
  to the flash when the RAM ring has nothing older, but the app does not page that far back yet).
- ✅ **Live push** — done: the main loop sends what is new every 250 ms as a `history` message (§5.1); the app polls
  only as a safety net once it has seen one.
- **Rule/schedule/timer names** in events: they carry the slot number, which is reused, so "Rule 2 ran" can name a
  different rule later; the action it took is in the event, which is what people read.
- ✅ **Why a command was sent** — done: `command` events carry their source (`core::CmdSource`: console, app, rule,
  schedule, timer, scene, matter, reconcile). The brain sets it per task around the send (`CmdSrcScope`); a rule's
  fire hook sets it for the engine's own send. A scene's commands say `scene`, the `scene` event says which and via what.
- **Noise control** (done): `core::StateDedup` drops a `state` equal to the last recorded value, and
  `core::ChipEventGate` records `rebooted` / `flapping` once a minute per chip (a thread-c6 crash loop had pushed
  ~1900 events through a 256-event ring in an hour).

## 8. Human-facing surface (beyond console)

Once the internals are honest, the outer surface:

- ~~**Small web UI** on the brain~~ replaced by a separate client: the hub serves
  no UI/static files, only the WebSocket+JSON protocol in
  [app-protocol.md](app-protocol.md); the app (Expo, iOS/Android/web) lives in
  `app/`.
- **Notifications** — Telegram / MQTT / Home Assistant webhook on
  interesting events ("front door opened at 03:12").
- **A tiny status LED** driven by the on-board WS2812 (GPIO21) — green
  hub healthy, amber degraded, red offline.

## 9. Multi-user / auth (much later)

The app protocol now has a shared token (constant-time compare, lockout) over TLS with a
pinned certificate. What is still missing is per-user identity and per-source ACLs. Matter's own fabric ACLs cover that half of the
world, so scope this carefully.

## 10. Testing

Host tests cover `libhubproto` and `core` in isolation (including the
reconciler, chip monitor, OTA and persistent rules). What's missing:

- **Multi-bus tests** — `ChipRouter` in `core` (once it earns its move) with
  two `InMemoryLink` legs, routing/fan-out.
- **Rules with a real clock injection**, sunset conditions.
- **Console command tests** — a fake serial in/out that drives commands
  end-to-end.

## Order-of-work suggestion

Done: Wi-Fi + SNTP, persistent timers, recurring schedules, rule constraints, entity names, desired-state + reconciler,
persistent rules + `rule` console command, chip health watchdog, `self` entities, scenes (and schedules/timers/rules
that apply them), the app protocol + client ([app-protocol.md](app-protocol.md)): wss + token + pinning, mDNS,
management requests, pair/unpair/identify.

1. ✅ **Structured event stream** — done (§7); a persistent sink and the recorder are open.
2. **First-time Wi-Fi setup without a console** — SoftAP/BLE (§3): done on the hub, not verified over the air.
3. **Phone build** of the app's native module (not verified on a device) — see app-protocol §10.

Related backlogs: [Zigbee](zigbee-backlog.md), [Matter](matter-backlog.md).
Cross-cutting design questions: [../backlog.md](backlog.md).
