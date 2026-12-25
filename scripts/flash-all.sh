#!/usr/bin/env bash
# Flash all three boards of the hub, in the order they need each other.
#
# The point of this script: the hub must be rebuildable by someone who is not
# the author, from a fresh checkout and one USB hub, without knowing which
# board is which. It encodes the three things that are easy to get wrong:
#
#   1. **Which board is which.** The USB ports swap when a board is re-plugged,
#      so the port is looked up by the board's MAC, never by name. The MACs
#      are the ones of the boards this hub was developed on — override them
#      with --brain-mac / --zigbee-mac / --thread-mac if yours differ (the
#      MAC is printed by `esptool.py -p <port> chip_id`).
#   2. **What must not be erased.** Every board keeps its NVS: the Zigbee
#      network lives in `zb_storage` (re-pairing every device to fix a
#      firmware update would be absurd), the Thread dataset and the Matter
#      fabric live in NVS (a re-flash must not orphan the devices already
#      commissioned into the hub), and the brain's NVS holds the Wi-Fi
#      credentials, the web token, the entity names, the rules, the scenes
#      and the desired state. So NVS is never written and the flash is
#      never erased.
#   3. **The order.** The brain first (it is the one that talks to the other
#      two), then the Zigbee coordinator, then the Thread/Matter chip.
#   4. **Which app a board carries.** The two C6s are the same hardware, so
#      only the app on the flash tells them apart — and putting the wrong
#      one there is not cosmetic: the Matter commissioner's image speaks as
#      chip 0x02, so writing it over the Zigbee coordinator makes the
#      coordinator vanish from the hub and the app shows no Zigbee devices
#      at all. So the project name is read off the board before anything is
#      written, and a mismatch is refused (--force overrides).
#
# Usage:
#   scripts/flash-all.sh                    # build what is missing, flash all three
#   scripts/flash-all.sh --no-build         # flash the images that are already built
#   scripts/flash-all.sh --only brain       # one board: brain | zigbee | thread
#   scripts/flash-all.sh --dry-run          # print what would be done
#   scripts/flash-all.sh --erase            # also erase the flash (loses NVS!)
#   scripts/flash-all.sh --force            # write even if the board carries another app
#
# Environment:
#   ESPTOOL=...        the esptool.py to use
#   BRAIN_MAC=...      the MAC of the brain, if it is not the default
#   ZIGBEE_MAC=...     ditto for the Zigbee coordinator
#   THREAD_MAC=...     ditto for the Thread/Matter chip

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ESPTOOL="${ESPTOOL:-$HOME/.platformio/packages/tool-esptoolpy/esptool.py}"

# The boards this hub was developed on. The MACs are stable per board; the
# port names are not. They are *defaults*, not a requirement: the two
# ESP32-C6s cannot be told apart by the hardware alone (the Zigbee one has
# no console prompt — it logs only on events), so the human maps them with
# --zigbee-mac / --thread-mac. `scripts/flash-all.sh --list` prints what is
# plugged in.
BRAIN_MAC="${BRAIN_MAC:-10:51:DB:5E:F8:94}"   # ESP32-S3, the brain
ZIGBEE_MAC="${ZIGBEE_MAC:-}"                   # ESP32-C6, the Zigbee coordinator
THREAD_MAC="${THREAD_MAC:-AC:EB:E6:DA:FC:08}"  # ESP32-C6, the Thread/Matter chip

BUILD=1
DRY_RUN=0
ERASE=0
ONLY=""
LIST=0
FORCE=0

while [ $# -gt 0 ]; do
  case "$1" in
    --no-build) BUILD=0 ;;
    --dry-run) DRY_RUN=1 ;;
    --erase) ERASE=1 ;;
    --list) LIST=1 ;;
    --force) FORCE=1 ;;
    --only) ONLY="${2:-}"; shift ;;
    --brain-mac) BRAIN_MAC="${2:-}"; shift ;;
    --zigbee-mac) ZIGBEE_MAC="${2:-}"; shift ;;
    --thread-mac) THREAD_MAC="${2:-}"; shift ;;
    -h|--help) sed -n '2,42p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done

log()  { printf '%s\n' "$*"; }
step() { printf '\n=== %s\n' "$*"; }
die()  { printf '%s\n' "$*" >&2; exit 1; }

# The Espressif USB JTAG/serial unit puts the chip's MAC into the USB
# serial-number descriptor, and sysfs has it right there. This is the same
# lookup flash-thread-c6-matter.sh does — the port names swap on every
# re-plug, the MACs do not.
upper() { printf '%s' "$1" | tr '[:lower:]' '[:upper:]'; }

# The ports a board can appear on. Linux names them ttyACM*/ttyUSB*, macOS
# cu.usbmodem*; globbing both costs nothing and means one script for both.
tty_ports() {
  local port
  for port in /dev/ttyACM* /dev/ttyUSB* /dev/cu.usbmodem*; do
    [ -e "$port" ] && printf '%s\n' "$port"
  done
}

port_for_mac() {
  local mac="$1" t serial
  mac="$(upper "$mac")"
  for t in /sys/class/tty/ttyACM* /sys/class/tty/ttyUSB*; do
    [ -e "$t" ] || continue
    serial="$(cat "$t/device/../serial" 2>/dev/null || true)"
    if [ "$(upper "$serial")" = "$mac" ]; then
      echo "$t" | sed 's#.*/##'
      return 0
    fi
  done
  return 1
}

# Ask esptool what chip sits on a port and what its MAC is. This is the only
# way to tell an ESP32-S3 from an ESP32-C6 without asking the human.
chip_on_port() {
  local port="$1" out
  for chip in esp32s3 esp32c6; do
    out="$(timeout 15 python3 "$ESPTOOL" --chip "$chip" -p "$port" \
      --after no_reset --connect-attempts 2 chip_id 2>/dev/null || true)"
    if printf '%s' "$out" | grep -qi "MAC:"; then
      # The C6 prints "BASE MAC:" (the burned-in one), the S3 only "MAC:" —
      # and the S3's is the Wi-Fi MAC, which is what the USB serial-number
      # descriptor carries too, so it is the one to match against.
      local mac
      mac="$(printf '%s\n' "$out" \
        | sed -n 's/^BASE MAC: *\([0-9a-fA-F:]\{17\}\).*/\1/p' \
        | head -1)"
      if [ -z "$mac" ]; then
        mac="$(printf '%s\n' "$out" \
          | sed -n 's/^MAC: *\([0-9a-fA-F:]\{17\}\).*/\1/p' \
          | head -1)"
      fi
      printf '%s %s' "$chip" "$mac"
      return 0
    fi
  done
  return 1
}

# List every board that is plugged in, with its chip type and MAC. The two
# ESP32-C6s cannot be told apart by the hardware alone (the Zigbee one has
# no console prompt), so the human maps them with --zigbee-mac / --thread-mac;
# this listing is what they need to do that.
# The fallback for a machine with no sysfs (macOS): ask every port which
# chip and MAC it carries, and keep the one that matches.
port_by_asking() {
  local mac port info
  mac="$(upper "$1")"
  while read -r port; do
    [ -n "$port" ] || continue
    if info="$(chip_on_port "$port")"; then
      if [ "$(upper "${info##* }")" = "$mac" ]; then
        printf '%s' "$port"
        return 0
      fi
    fi
  done <<EOF
$(tty_ports)
EOF
  return 1
}

list_boards() {
  local port info mac
  while read -r port; do
    [ -n "$port" ] || continue
    if info="$(chip_on_port "$port")"; then
      mac="${info##* }"
      printf '  %-14s %-10s %s\n' "$port" "${info%% *}" "$mac"
    else
      printf '  %-14s %-10s %s\n' "$port" "?" "(could not be read)"
    fi
  done <<EOF
$(tty_ports)
EOF
}

find_port() {
  local mac="$1" chip="$2" port
  [ -n "$mac" ] || return 1
  port="$(port_for_mac "$mac" || true)"
  if [ -z "$port" ]; then
    port="$(port_by_asking "$mac" || true)"
  fi
  [ -n "$port" ] || return 1
  # port_for_mac returns the bare name (ttyACM1), port_by_chip_id the full
  # path — so the prefix is added only when it is missing.
  case "$port" in
    /dev/*) ;;
    *) port="/dev/$port" ;;
  esac
  echo "$port"
}

run() {
  if [ "$DRY_RUN" = "1" ]; then
    printf '  would run: %s\n' "$*"
    return 0
  fi
  "$@"
}

# The app's project name, read out of the flash.
#
# The ESP-IDF image starts with an 8-byte image header, and the
# esp_app_desc_t sits right behind it: the magic word, then the version, the
# project name and the build time. Reading the first 0x100 bytes of the app
# partition is enough, and it is far cheaper than pulling the whole image
# down.
read_project_name() {
  local port="$1" chip="$2" app_off="$3" tmp
  tmp="$(mktemp -d)" || return 1
  # shellcheck disable=SC2064
  trap "rm -rf '$tmp'" RETURN
  python3 "$ESPTOOL" --chip "$chip" -p "$port" -b 460800 --after no_reset \
    read_flash "$app_off" 0x100 "$tmp/head.bin" >/dev/null 2>&1 || return 1
  python3 - "$tmp/head.bin" <<'PY' || return 1
import sys
data = open(sys.argv[1], 'rb').read()
# esp_app_desc_t: magic_word(4) secure_version(4) reserv1[2](8) version[32]
#                  project_name[32] time[16] date[16] idf_ver[32]
magic = data.find(b'\x32\x54\xcd\xab')
if magic < 0:
    sys.exit(1)
off = magic + 16 + 32          # skip the header words and the version string
name = data[off:off + 32].split(b'\x00')[0].decode('utf-8', 'replace')
if not name:
    sys.exit(1)
print(name)
PY
}

if [ "$LIST" = "1" ]; then
  log "the boards that are plugged in:"
  list_boards
  log ""
  log "The two ESP32-C6s cannot be told apart by the hardware alone (the Zigbee"
  log "one has no console prompt — it logs only on events). Map them with:"
  log "  --zigbee-mac <MAC> --thread-mac <MAC>"
  exit 0
fi

if [ ! -f "$ESPTOOL" ] && [ "$BUILD" = "1" ]; then
  # PlatformIO ships esptool; the Matter image is built in Docker, but the
  # tool itself is the same one.
  if [ ! -f "$ESPTOOL" ]; then
    log "note: esptool not found at $ESPTOOL (set ESPTOOL=...)"
  fi
fi

# --------------------------------------------------------------------------
# The three boards. Each one knows: what to build, where the image lands,
# where the partition table lands, and what must survive the flash.
# --------------------------------------------------------------------------

flash_board() {
  # $1 name, $2 mac, $3 chip (esptool's name), $4 build dir, $5 image file,
  # $6 partition-table file (the CSV), $7 bootloader file, $8 ota_data file,
  # $9 app offset, ${10} partition offset, ${11} the flag that names this board
  # ${12} the project name the board is supposed to carry ("" = do not check)
  local name="$1" mac="$2" chip="$3" build="$4" image="$5" parts="$6" boot="$7" \
        otadata="$8" app_off="$9" part_off="${10}" slug="${11}" want_project="${12}"

  step "$name"

  local port
  port="$(find_port "$mac" "$chip" || true)"
  if [ -z "$port" ]; then
    if [ "$DRY_RUN" = "1" ]; then
      log "  would look for $name by MAC ($mac) and flash $image"
      port="/dev/<not found>"
    elif [ -z "$mac" ]; then
      die "the MAC of $name is not known. Run 'scripts/flash-all.sh --list' to see
     what is plugged in, then pass --${slug}-mac <MAC>."
    else
      die "could not find the $name by MAC ($mac). Plug it in, or pass --${slug}-mac <MAC>."
    fi
  else
    log "$name = $port ($mac)"
  fi

  # What is on the board right now? The two C6s look the same from the
  # outside, so the only thing that tells them apart is the app they carry —
  # and getting that wrong is not a cosmetic mistake: flashing the Matter
  # commissioner's image over the Zigbee coordinator makes the coordinator
  # vanish from the hub (it never speaks as chip 0x01), and the hub then
  # shows no Zigbee devices at all. (2026-12-06: exactly that happened.)
  #
  # So read the project name out of the flash before writing anything, and
  # refuse when the board carries a *different* app — unless the human says
  # so with --force.
  if [ -n "$want_project" ] && [ "$DRY_RUN" != "1" ] && [ "$FORCE" != "1" ]; then
    local have_project
    have_project="$(read_project_name "$port" "$chip" "$app_off" || true)"
    if [ -n "$have_project" ] && [ "$have_project" != "$want_project" ]; then
      die "$name ($port, $mac) carries '$have_project', but this board should carry
     '$want_project'. Refusing to write — that is how the Zigbee coordinator
     got overwritten with the commissioner's image.
     If you really mean it: --force"
    elif [ -n "$have_project" ]; then
      log "  the board already carries '$have_project'"
    else
      log "  note: could not read the project name off the board (continuing)"
    fi
  fi

  # The table that goes into the flash is the *built* binary, not the CSV:
  # esptool writes bytes, and the CSV is a source for the build, not an
  # image. PlatformIO names it `partitions.bin`, the CMake build puts it in
  # `partition_table/partition-table.bin` — take whichever exists.
  local built_table=""
  for candidate in "$build/partition_table/partition-table.bin" "$build/partitions.bin"; do
    [ -f "$candidate" ] && { built_table="$candidate"; break; }
  done
  if [ -z "$built_table" ]; then
    die "no built partition table in $build — build the board first."
  fi

  # The image must fit its slot, or the bootloader comes up blank. The slot
  # size comes from the partition table the image was built with — the binary
  # in the build directory, which is what was actually written into the flash.
  if [ -f "$image" ]; then
    local image_bytes slot_bytes=""
    image_bytes="$(wc -c <"$image")"
    slot_bytes="$(python3 "$ROOT/scripts/partition-table.py" "$built_table" --slot ota_0 2>/dev/null || true)"
    if [ -z "$slot_bytes" ]; then
      # No slot in the table — fall back to the CSV (the size is written in hex).
      local csv_slot
      csv_slot="$(awk -F, '/^ota_0/ { gsub(/[ \t]/, "", $5); print $5 }' "$parts" 2>/dev/null || true)"
      [ -n "$csv_slot" ] && slot_bytes=$(( csv_slot ))
    fi
    if [ -n "$slot_bytes" ] && [ "$slot_bytes" != "0" ] && [ "$image_bytes" -gt "$slot_bytes" ]; then
      die "the $name image is $image_bytes bytes, the ota_0 slot holds $slot_bytes — it would not boot."
    fi
    log "image $image_bytes B fits the ${slot_bytes:-?} B slot"
  elif [ "$DRY_RUN" != "1" ]; then
    die "missing $image — build it first (or drop --no-build)."
  fi

  local args=(--chip "$chip" -p "$port" -b 460800
              --after no_reset --connect-attempts 6
              write_flash --flash_mode dio --flash_freq 80m)

  # --erase is opt-in and never the default: it is the difference between
  # "update the firmware" and "re-pair every Zigbee device in the house".
  if [ "$ERASE" = "1" ]; then
    log "WARNING: erasing the flash — the Zigbee network / the Matter fabric / the saved Wi-Fi are gone."
    run python3 "$ESPTOOL" --chip "$chip" -p "$port" erase_flash
  fi

  # PlatformIO calls the app image `firmware.bin` and puts the bootloader in
  # the build root; the CMake/IDF build calls it `<project>.bin` and puts the
  # bootloader in `bootloader/`. Take whichever exists.
  local boot="$build/bootloader/bootloader.bin"
  [ -f "$boot" ] || boot="$build/bootloader.bin"
  if [ ! -f "$boot" ]; then
    die "no bootloader in $build — build the board first."
  fi

  run python3 "$ESPTOOL" "${args[@]}" \
    0x0     "$boot" \
    "$part_off" "$built_table" \
    "$app_off" "$image" || {
    # A chip that is crashing reboots in the middle of the write and takes
    # the USB connection with it ("No serial data received"). The window
    # between two crashes is about as long as the write, so a couple of
    # attempts land.
    for attempt in 2 3; do
      log "write attempt $attempt"
      sleep 3
      if run python3 "$ESPTOOL" "${args[@]}" \
          0x0     "$boot" \
          "$part_off" "$built_table" \
          "$app_off" "$image"; then
        break
      fi
    done
  }
}

# ---------------------------------------------------------------------- brain
build_brain() {
  step "build: the brain (PlatformIO — the hub does not carry Matter)"
  if [ "$DRY_RUN" = "1" ]; then
    log "  would run: (cd firmware/brain-s3 && pio run -e brain-s3-n16r8)"
    return 0
  fi
  # The brain carries no Matter: no CHIP stack, no commissioner, no bridge. The
  # Matter co-processor holds the commissioner and the fabric; the brain only
  # speaks hubproto with it. That is what gives the plugin runtime (WAMR) the
  # internal DRAM it needs — 185 KB free instead of 13 KB.
  # See docs/commissioner-swap.md.
  (cd "$ROOT/firmware/brain-s3" && pio run -e brain-s3-n16r8)
}

flash_brain() {
  # The brain's image is built by PlatformIO into .pio/build/<env>/.
  local build="$ROOT/firmware/brain-s3/.pio/build/brain-s3-n16r8"
  local image="$build/firmware.bin"
  if [ ! -f "$image" ]; then
    die "missing $image — build the brain with (cd firmware/brain-s3 && pio run -e brain-s3-n16r8)"
  fi

  # The brain runs on two boards: the 4 MB ESP32-S3-Zero and the 16 MB
  # ESP32-S3-WROOM-1 N16R8 (the current one). They need different partition
  # tables, and the table decides the size of the OTA slots — writing the
  # wrong one leaves a board that boots but cannot be updated.
  #
  # Which board the image was built for is decided by the build directory:
  # the table it used is in partition_table/partition-table.bin (the CMake
  # build) or partitions.bin (PlatformIO), and the two layouts differ in the
  # size of ota_0 (0x400000 for the N16R8, 0x1F0000 for the Zero). Read it
  # back from the binary rather than guessing — the two boards are otherwise
  # identical on USB.
  local table=""
  for candidate in "$build/partition_table/partition-table.bin" "$build/partitions.bin"; do
    [ -f "$candidate" ] && { table="$candidate"; break; }
  done
  local parts="$ROOT/firmware/brain-s3/partitions-n16r8.csv"
  if [ -n "$table" ] && \
     python3 "$ROOT/scripts/partition-table.py" "$table" --slot-size 0x1F0000 >/dev/null 2>&1; then
    parts="$ROOT/firmware/brain-s3/partitions.csv"
  fi

  flash_board "the brain" "$BRAIN_MAC" esp32s3 "$build" \
    "$image" "$parts" \
    "$build/bootloader.bin" \
    "$build/ota_data_initial.bin" \
    0x20000 0x8000 brain keystone_brain_s3
}

# --------------------------------------------------------------------- zigbee
build_zigbee() {
  step "build: the Zigbee coordinator (ESP-IDF 5.5)"
  if [ "$DRY_RUN" = "1" ]; then
    log "  would run: docker run --rm -v \$PWD:/project espressif/esp-matter:release-v1.6_idf_v5.5.5 \\"
    log "               bash -lc 'cd /project/firmware/zigbee-c6 && rm -f sdkconfig sdkconfig.old && \\"
    log "                         idf.py -B build-docker set-target esp32c6 && idf.py -B build-docker build'"
    return 0
  fi
  # The Zigbee SDK needs ESP-IDF 5.5; the esp-matter image has it.
  #
  # Two traps, both hit while bringing the coordinator back (2026-12-06):
  #
  # 1. The image's entrypoint is a *login* shell, so it `cd`s to its own
  #    /opt/espressif/esp-matter and ignores docker's `-w`. The `cd` has to
  #    be inside the command, like scripts/matter-build.sh does it.
  # 2. A stale `sdkconfig` from another target makes IDF build for the wrong
  #    chip: the Zigbee SDK ships libzboss_port.native.a for esp32c6 but not
  #    for esp32, and the link fails with a confusing "missing and no known
  #    rule to make it". `sdkconfig` is generated and gitignored, so the fix
  #    is to throw it away and set the target again.
  docker run --rm -v "$ROOT:/project" \
    espressif/esp-matter:release-v1.6_idf_v5.5.5 \
    bash -lc "cd /project/firmware/zigbee-c6 && rm -f sdkconfig sdkconfig.old && \
      idf.py -B build-docker set-target esp32c6 && idf.py -B build-docker build"
}

flash_zigbee() {
  # The image lands in `build-docker` when it is built in the esp-matter
  # container and in `build` when it is built with a native ESP-IDF 5.5 — take
  # whichever exists.
  local build=""
  for candidate in "$ROOT/firmware/zigbee-c6/build-docker" "$ROOT/firmware/zigbee-c6/build"; do
    if [ -f "$candidate/keystone_zigbee_c6.bin" ]; then
      build="$candidate"
      break
    fi
  done
  [ -n "$build" ] || build="$ROOT/firmware/zigbee-c6/build-docker"

  flash_board "the Zigbee coordinator" "$ZIGBEE_MAC" esp32c6 "$build" \
    "$build/keystone_zigbee_c6.bin" "$ROOT/firmware/zigbee-c6/partitions.csv" \
    "$build/bootloader/bootloader.bin" \
    "$build/ota_data_initial.bin" \
    0x20000 0x8000 zigbee keystone_zigbee_c6
}

# --------------------------------------------------------------------- thread
build_thread() {
  step "build: the Thread/Matter chip (the esp-matter image)"
  if [ "$DRY_RUN" = "1" ]; then
    log "  would run: scripts/matter-build.sh thread-c6"
    return 0
  fi
  "$ROOT/scripts/matter-build.sh" thread-c6
}

flash_thread() {
  local build="$ROOT/firmware/thread-c6/build"
  # The Matter image is built with the esp-matter partition table (two 1.92
  # MB slots), so the table and the offsets differ from the other boards.
  flash_board "the Thread/Matter chip" "$THREAD_MAC" esp32c6 "$build" \
    "$build/keystone_thread_c6.bin" "$ROOT/firmware/thread-c6/partitions.csv" \
    "$build/bootloader/bootloader.bin" \
    "$build/ota_data_initial.bin" \
    0x20000 0xc000 thread keystone_thread_c6
}

# --------------------------------------------------------------------------

run_board() {
  case "$1" in
    brain)  [ "$BUILD" = "1" ] && build_brain;  flash_brain ;;
    zigbee) [ "$BUILD" = "1" ] && build_zigbee; flash_zigbee ;;
    thread) [ "$BUILD" = "1" ] && build_thread; flash_thread ;;
    *) die "unknown board: $1" ;;
  esac
}

if [ -n "$ONLY" ]; then
  run_board "$ONLY"
  exit 0
fi

log "the three boards of the hub:"
log "  the brain            $BRAIN_MAC   (ESP32-S3, PlatformIO)"
log "  the Zigbee coord.    $ZIGBEE_MAC  (ESP32-C6, ESP-IDF 5.5)"
log "  the Thread/Matter    $THREAD_MAC  (ESP32-C6, the esp-matter image)"
log ""
log "NVS is never written and the flash is never erased, so the Zigbee"
log "network, the Matter fabric, the Wi-Fi credentials and the rules survive."

# The brain first: it is the one that talks to the other two, and if it is
# not up yet the co-processors have nobody to introduce themselves to.
run_board brain
run_board zigbee
run_board thread

step "done"
log "The hub is flashed. Plug in the devices, open the app, and add them."
