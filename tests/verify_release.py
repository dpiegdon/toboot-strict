#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
"""Structural checks of the release images built by `make release`.

Checks that the boosted updater is exactly what booster/main.c expects at
run time (booster program, then struct booster_data {payload_size, xxhash32},
then the payload) and that the payload is byte-identical to the released
Toboot image; that the .dfu file is the .bin plus a valid DFU suffix for
1209:70b1; and that the Toboot image carries the expected version string and
still ends below the first free page of upstream v2.0-rc7 (page 6), so that
applications placed right after upstream Toboot keep working.

Usage: verify_release.py --name NAME --version VERSION
                         --booster booster.bin --booster-elf booster.elf DIR
"""
import argparse
import os
import struct
import subprocess
import sys
import zlib

BOOSTER_SEED = 0x68D9D190
V2_MAGIC = 0x907070B2
PAGE = 1024
FLASH_SIZE = 65536
APP_BASE = 0x4000
UPSTREAM_FIRST_FREE_PAGE = 6

P1, P2, P3, P4, P5 = 2654435761, 2246822519, 3266489917, 668265263, 374761393
M32 = 0xFFFFFFFF


def _rotl(x, r):
    return ((x << r) | (x >> (32 - r))) & M32


def xxh32(data, seed=0):
    """Reference XXH32 (little-endian input), as in booster/xxhash.c."""
    n = len(data)
    i = 0
    if n >= 16:
        v = [(seed + P1 + P2) & M32, (seed + P2) & M32, seed & M32, (seed - P1) & M32]
        while i + 16 <= n:
            for k in range(4):
                lane = struct.unpack_from("<I", data, i + 4 * k)[0]
                v[k] = (_rotl((v[k] + lane * P2) & M32, 13) * P1) & M32
            i += 16
        h = (_rotl(v[0], 1) + _rotl(v[1], 7) + _rotl(v[2], 12) + _rotl(v[3], 18)) & M32
    else:
        h = (seed + P5) & M32
    h = (h + n) & M32
    while i + 4 <= n:
        h = (_rotl((h + struct.unpack_from("<I", data, i)[0] * P3) & M32, 17) * P4) & M32
        i += 4
    while i < n:
        h = (_rotl((h + data[i] * P5) & M32, 11) * P1) & M32
        i += 1
    h ^= h >> 15
    h = (h * P2) & M32
    h ^= h >> 13
    h = (h * P3) & M32
    h ^= h >> 16
    return h


failures = 0


def check(cond, msg):
    global failures
    print(("ok    " if cond else "FAIL  ") + msg)
    if not cond:
        failures += 1


def nm(elf):
    out = subprocess.run(["arm-none-eabi-nm", elf], check=True,
                         capture_output=True, text=True).stdout
    syms = {}
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    return syms


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--booster", required=True)
    ap.add_argument("--booster-elf", required=True)
    ap.add_argument("dir")
    a = ap.parse_args()

    # xxh32 self-test against the known value for empty input / seed 0
    check(xxh32(b"") == 0x02CC5D05, "xxh32 implementation self-test")

    tb = open(os.path.join(a.dir, a.name + ".bin"), "rb").read()
    elf = os.path.join(a.dir, a.name + ".elf")
    boosted = open(os.path.join(a.dir, a.name + "-boosted.bin"), "rb").read()
    dfu = open(os.path.join(a.dir, a.name + "-boosted.dfu"), "rb").read()
    booster = open(a.booster, "rb").read()

    # --- Toboot image -------------------------------------------------
    s = nm(elf)
    image_end = s["_eflash"] + (s["_edtext"] - s["_sdtext"])
    first_free = (image_end + PAGE - 1) // PAGE
    print("      toboot image: %d bytes, tb_first_free_address() = %#x (page %d)"
          % (len(tb), first_free * PAGE, first_free))
    print("      RAM: .dtext ends %#x, .bss %#x..%#x, %d bytes left for the stack"
          % (s["_edtext"], s["_sbss"], s["_ebss"], 0x20002000 - s["_ebss"]))
    check(len(tb) == image_end, "toboot.bin length matches the linked image (_eflash + .dtext)")
    check(first_free == UPSTREAM_FIRST_FREE_PAGE,
          "Toboot ends in page %d like upstream v2.0-rc7 (apps may start at page %d)"
          % (UPSTREAM_FIRST_FREE_PAGE - 1, UPSTREAM_FIRST_FREE_PAGE))
    check(len(tb) <= s["__bl_end__"], "Toboot fits in its 8 KiB bootloader region")
    magic, gen = struct.unpack_from("<IH", tb, 0x94)
    check(magic == V2_MAGIC and gen == 0x6FB0, "Toboot's own header at 0x94 (V2 magic, V1 compat)")
    product = ("Tomu Bootloader (0) " + a.version).encode("utf-16-le")
    idx = tb.find(product)
    check(idx >= 2 and tb[idx - 2] == 2 + len(product) and tb[idx - 1] == 3,
          "USB product string descriptor reads 'Tomu Bootloader (0) %s'" % a.version)
    check(2 + len(product) <= 255, "product string descriptor fits bLength")

    # --- Boosted updater ----------------------------------------------
    hdr = len(booster)
    check(boosted[:hdr] == booster, "boosted image starts with booster.bin")
    bsyms = nm(a.booster_elf)
    check(bsyms["booster_data"] == APP_BASE + hdr,
          "booster_data symbol (%#x) is right after booster.bin" % bsyms["booster_data"])
    size, xh = struct.unpack_from("<II", boosted, hdr)
    payload = boosted[hdr + 8:]
    check(size == len(tb), "payload_size (%d) equals toboot.bin length" % size)
    check(payload == tb, "embedded Toboot is byte-identical to %s.bin" % a.name)
    check(xh == xxh32(payload, BOOSTER_SEED), "payload xxhash32 (%#010x) is correct" % xh)
    check(size <= 65536, "payload_size passes booster's size check")
    check(bsyms["toboot_configuration"] == APP_BASE + 0x94, "booster header at 0x4094")
    bmagic, bgen, bstart = struct.unpack_from("<IHB", boosted, 0x94)
    check(bmagic == V2_MAGIC and bstart == 16, "booster has a V2 header with start page 16")
    pages = (size + PAGE - 1) // PAGE
    check(pages * PAGE <= bsyms["toboot_configuration"],
          "booster writes %d pages, all below its own header" % pages)
    check(APP_BASE + len(boosted) + (-len(payload) % PAGE) <= FLASH_SIZE,
          "boosted image and booster's page-wise read of the payload stay inside flash")

    # --- DFU suffix -----------------------------------------------------
    body, suffix = dfu[:-16], dfu[-16:]
    bcd_dev, pid, vid, bcd_dfu, sig, blen, crc = struct.unpack("<HHHH3sBI", suffix)
    check(body == boosted, ".dfu body is identical to the .bin")
    check(vid == 0x1209 and pid == 0x70B1, "DFU suffix VID:PID is 1209:70b1")
    check(sig == b"UFD" and blen == 16 and bcd_dfu == 0x0100, "DFU suffix signature/length/version")
    check(crc == (zlib.crc32(dfu[:-4]) ^ M32), "DFU suffix CRC")

    print("\n%s" % ("all release checks passed" if not failures else "%d release check(s) FAILED" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
