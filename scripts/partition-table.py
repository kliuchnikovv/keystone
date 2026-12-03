#!/usr/bin/env python3
"""Read an ESP-IDF partition table binary.

The partition table is what tells the flasher how big an OTA slot is — and
writing an image that does not fit its slot leaves a board that boots to
nothing. The binary format is small but not obvious, so it is decoded here
once instead of in shell (where the offsets are unreadable):

    esp_partition_info_t {
        uint16_t magic;        // 0x50AA, or 0xEBEB for the MD5 entry
        uint8_t  type;         // 0x00 = app, 0x01 = data
        uint8_t  subtype;
        uint32_t offset;       // little endian
        uint32_t size;         // little endian
        uint8_t  label[16];
        uint32_t flags;
    }

The magic is **two** bytes (0x50AA), so the entry is 32 bytes with the
fields at these offsets: magic 0-1, type 2, subtype 3, offset 4-7, size
8-11, label 12-27, flags 28-31. The table itself starts with a 32-byte MD5
of the entries, so the entries begin at offset 32.

Usage:
    scripts/partition-table.py <table.bin>            # print every entry
    scripts/partition-table.py <table.bin> --slot ota_0   # the size of a slot
    scripts/partition-table.py <table.bin> --slot-size 0x400000  # the size of
                                                               # whichever slot
                                                               # has it
"""

import struct
import sys

ENTRY = 32
MAGIC = 0xAA
HEADER = 32  # the MD5 of the entries


def entries(path):
    with open(path, "rb") as fh:
        data = fh.read()
    out = []
    off = HEADER
    while off + ENTRY <= len(data):
        raw = data[off : off + ENTRY]
        if raw[0] != MAGIC:
            break
        typ, sub = raw[2], raw[3]
        poff, size = struct.unpack("<II", raw[4:12])
        label = raw[12:28].split(b"\x00")[0].decode("utf-8", "replace")
        out.append((label, typ, sub, poff, size))
        off += ENTRY
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    path = argv[1]
    try:
        table = entries(path)
    except OSError as exc:
        print(f"cannot read {path}: {exc}", file=sys.stderr)
        return 1
    if not table:
        print(f"{path} holds no partition entries", file=sys.stderr)
        return 1

    if "--slot" in argv:
        want = argv[argv.index("--slot") + 1]
        for label, _t, _s, _o, size in table:
            if label == want:
                print(size)
                return 0
        print(f"no partition named {want} in {path}", file=sys.stderr)
        return 1

    if "--slot-size" in argv:
        # The size of the first slot that has this size — used to tell which
        # board an image was built for (the brain has two layouts). The slot
        # is named ota_0, so the label is the reliable thing to match.
        want = int(argv[argv.index("--slot-size") + 1], 0)
        for label, _t, _s, _o, size in table:
            if size == want and label.startswith("ota_"):
                print(size)
                return 0
        print(f"no ota_ slot of size {want} in {path}", file=sys.stderr)
        return 1

    for label, typ, sub, poff, size in table:
        print(f"{label:16} type=0x{typ:02x} sub=0x{sub:02x} off=0x{poff:06x} size=0x{size:06x}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
