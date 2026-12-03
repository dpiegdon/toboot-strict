#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
"""Structural checks of the release images built by `make release`.

* The bootloader image: its length matches the link, it fits into pages
  0..7 (the application area starts at page 8), enough RAM is left for the
  stack, its own header at 0x94, and the USB product string reads
  "toboot-strict (0) <version>".
* The boosted updater: linked at 0x4000 with a Toboot V2 header, start 16,
  so that upstream Toboot, toboot-strict.1 and toboot-strict 3.0 all install
  it at page 16 (for toboot-strict 3.0 this is checked against a model of its
  block-0 rule); it carries a byte-identical copy of the bootloader with the
  correct length and xxHash, laid out the way updater/main.c expects, and
  passes the booster's own checks of the payload (size within pages 0..7,
  plausible vectors).
* The .dfu file is the .bin plus a valid DFU suffix for 1209:70b1.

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
STRICT_MAGIC = 0x57C7B002
PAGE = 1024
FLASH_SIZE = 65536
APP_PAGE = 8
APP_BASE = APP_PAGE * PAGE
RAM_START, RAM_END = 0x20000008, 0x20002000
MIN_STACK = 512
BOOSTER_BASE = 0x4000

P1, P2, P3, P4, P5 = 2654435761, 2246822519, 3266489917, 668265263, 374761393
M32 = 0xFFFFFFFF


def _rotl(x, r):
    return ((x << r) | (x >> (32 - r))) & M32


def xxh32(data, seed=0):
    """Reference XXH32 (little-endian input), as in updater/xxhash.c."""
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


def strict_block0_page(b0):
    """Model of toboot-strict's block-0 rule (tb_image_page()): 8, 16 or 0."""
    sp, entry = struct.unpack_from("<II", b0, 0)
    magic, _gen, start = struct.unpack_from("<IHB", b0, 0x94)
    v1 = struct.unpack_from("<I", b0, 0x98)[0]
    if magic == STRICT_MAGIC:
        page = 8 if start == 8 else 0
    elif magic == V2_MAGIC:
        page = 16 if start == 16 else 0
    elif v1 & 0xFFFF == 0x6FB0 and (v1 >> 16) & 0xFF != 16:
        page = 0
    else:
        page = 16
    # the reset vector must lie in the program's own part of the flash
    if not (page and RAM_START <= sp <= RAM_END and page * PAGE <= entry < FLASH_SIZE):
        return 0
    return page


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
    boosted = open(os.path.join(a.dir, a.name + "-boosted.bin"), "rb").read()
    dfu = open(os.path.join(a.dir, a.name + "-boosted.dfu"), "rb").read()
    booster = open(a.booster, "rb").read()

    # --- Bootloader image ---------------------------------------------
    s = nm(os.path.join(a.dir, a.name + ".elf"))
    image_end = s["_eflash"] + (s["_edtext"] - s["_sdtext"])
    stack = RAM_END - s["_ebss"]
    print("      bootloader image: %d bytes (%d of 8 pages, %d bytes to spare); "
          "RAM: .dtext ends %#x, .bss %#x..%#x, %d bytes left for the stack"
          % (len(tb), (len(tb) + PAGE - 1) // PAGE, APP_BASE - len(tb),
             s["_edtext"], s["_sbss"], s["_ebss"], stack))
    check(len(tb) == image_end, "bootloader length matches the linked image (_eflash + .dtext)")
    check(len(tb) <= APP_BASE, "bootloader fits into pages 0..7 (below 0x2000)")
    check(s["__app_start__"] == APP_BASE, "application area starts at 0x2000 in the link")
    check(stack >= MIN_STACK, "at least %d bytes of RAM left for the stack" % MIN_STACK)
    # Code that runs while the flash is being written or erased must not be
    # in flash (the USB interrupt entry, in .startup, is the known exception:
    # it stalls until an erase is done).  Static functions may be inlined and
    # then have no symbol; those present must be in RAM.
    for f in ("program", "msc_wait", "invalidate", "page_blank", "dfu_getstatus",
              "dfu_download", "end_download", "updater", "memcpy"):
        if f in s:
            check(s[f] >= 0x20000000, "%s runs from RAM (%#x)" % (f, s[f]))
    check("MSC_Handler" not in s, "no flash interrupt handler is linked")
    magic, gen = struct.unpack_from("<IH", tb, 0x94)
    check(magic == V2_MAGIC and gen == 0x6FB0, "bootloader's own header at 0x94 (as upstream)")
    product = ("toboot-strict (0) " + a.version).encode("utf-16-le")
    idx = tb.find(product)
    check(idx >= 2 and tb[idx - 2] == 2 + len(product) and tb[idx - 1] == 3,
          "USB product string descriptor reads 'toboot-strict (0) %s'" % a.version)
    check(2 + len(product) <= 255, "product string descriptor fits bLength")

    # --- Boosted updater ----------------------------------------------
    hdr = len(booster)
    bs = nm(a.booster_elf)
    check(boosted[:hdr] == booster, "updater starts with booster.bin")
    check(bs["__vectors"] == BOOSTER_BASE, "booster linked at %#x" % BOOSTER_BASE)
    # The booster has no start-up code that copies .data to RAM; its final
    # erase-and-reset code (finish_flashing, placed in .data) only works
    # because the compiler inlines it into Reset_Handler.
    secs = subprocess.run(["arm-none-eabi-size", "-A", a.booster_elf], check=True,
                          capture_output=True, text=True).stdout
    data = [int(l.split()[1]) for l in secs.splitlines() if l.startswith(".data ")]
    check(data == [0], "booster has an empty .data section (finish_flashing inlined)")
    check("finish_flashing" not in bs, "finish_flashing has no symbol of its own (inlined)")
    check(BOOSTER_BASE <= bs["Reset_Handler"] < BOOSTER_BASE + hdr,
          "booster reset handler %#x lies inside the booster" % bs["Reset_Handler"])
    check(bs["booster_data"] == BOOSTER_BASE + hdr,
          "booster_data symbol (%#x) is right after booster.bin" % bs["booster_data"])
    check(bs["toboot_configuration"] == BOOSTER_BASE + 0x94, "booster header at 0x4094")
    bmagic, _bgen, bstart = struct.unpack_from("<IHB", boosted, 0x94)
    check(bmagic == V2_MAGIC and bstart == 16, "booster has a Toboot V2 header with start page 16")
    check(strict_block0_page(boosted[:PAGE]) == 16,
          "toboot-strict 3.0 accepts the updater's block 0 as a page-16 program")
    size, xh = struct.unpack_from("<II", boosted, hdr)
    payload = boosted[hdr + 8:]
    check(size == len(tb), "payload_size (%d) equals the bootloader length" % size)
    check(payload == tb, "embedded bootloader is byte-identical to %s.bin" % a.name)
    check(xh == xxh32(payload, BOOSTER_SEED), "payload xxhash32 (%#010x) is correct" % xh)
    check(1024 <= size <= APP_BASE and size % 4 == 0,
          "payload passes the booster's size check (1024..8192 bytes, whole words)")
    psp, pentry = struct.unpack_from("<II", payload, 0)
    check(0x20000000 < psp <= RAM_END and pentry < size,
          "payload vectors pass the booster's check (SP %#x in RAM, reset %#x inside it)"
          % (psp, pentry))
    check(BOOSTER_BASE + len(boosted) <= FLASH_SIZE, "updater fits into the flash")

    # --- DFU suffix -----------------------------------------------------
    body, suffix = dfu[:-16], dfu[-16:]
    _bcd_dev, pid, vid, bcd_dfu, sig, blen, crc = struct.unpack("<HHHH3sBI", suffix)
    check(body == boosted, ".dfu body is identical to the .bin")
    check(vid == 0x1209 and pid == 0x70B1, "DFU suffix VID:PID is 1209:70b1")
    check(sig == b"UFD" and blen == 16 and bcd_dfu == 0x0100, "DFU suffix signature/length/version")
    check(crc == (zlib.crc32(dfu[:-4]) ^ M32), "DFU suffix CRC")

    print("\n%s" % ("all release checks passed" if not failures else "%d release check(s) FAILED" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
