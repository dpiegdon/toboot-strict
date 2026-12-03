#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
"""Probe the download rules of the Toboot bootloader on a connected Tomu and
tell upstream Toboot, toboot-strict.1 and toboot-strict 3.0 (or later) apart.

Run it with the Tomu in bootloader mode, right after plugging it in (no other
download in this bootloader session).

1. The USB product string is read:
     upstream Toboot     "Tomu Bootloader (N) v2.0-rc7"
     toboot-strict.1     "Tomu Bootloader (N) v2.0-rc7+toboot-strict.1"
     toboot-strict 3.0     "toboot-strict (N) v3.0"
2. Probe A: one DFU_DNLOAD with block number PAGE (default 51) and 1024
   bytes of 0xFF, as the first block of a download.  toboot-strict (both
   versions) refuses it and writes nothing.  Upstream Toboot accepts it and
   ERASES flash page PAGE (and programs it with 0xFF): that page is lost.
   --unmapped uses block 64 (address 0x10000, past the flash) instead; see
   below.  If probe A is accepted, the script stops there.
3. Probe B (only if A was refused; writes nothing on either toboot-strict):
   a block 0 with a Toboot V2 header naming page 64.  toboot-strict.1
   refuses it because page 64 lies outside the flash (errADDRESS, 8);
   toboot-strict 3.0 refuses it because a Toboot header must name page 16
   (errFILE, 2).
4. If B says toboot-strict 3.0, further probes of its rules, each refused
   before anything is erased: a block 0 with the toboot-strict magic but
   start 16; with a Toboot V2 header naming page 8; with a stack pointer
   outside RAM; and a zero-length DNLOAD without a download (errNOTDONE, 9).

--erase-test (toboot-strict 3.0 only, DESTRUCTIVE, asks again): starts a
  download whose block 0 is a minimal page-16 program and counts the
  DFU_GETSTATUS requests answered with dfuDNBUSY while the bootloader erases
  pages 8 to 63 (one page per request: at least 56), then aborts the
  download.  Afterwards the application area is EMPTY: the installed
  firmware and everything it stored (keys) are gone, and nothing is
  bootable.  Re-plug the key: it must come up in the bootloader again
  (product string "toboot-strict (5) ..." or another reason), then install
  your firmware again.

--unmapped: on upstream Toboot the request of probe A is accepted and only
  the flash controller then refuses the address outside the flash.  That is
  how the EFM32HG reference manual describes it, but it has not been tried
  on a device: use it only on a key you could recover through SWD.

Requires python3 and pyusb (`pip install pyusb`, or the python3-usb /
python3-pyusb package) with libusb-1.0.  On Linux, access to the device
needs the usual udev rule for 1209:70b1 or root.
"""
import argparse
import struct
import sys
import time

DEFAULT_PAGE = 51
FORK_NAME = "toboot-strict"
V2_MAGIC = 0x907070B2
STRICT_MAGIC = 0x57C7B002

DFU_DNLOAD, DFU_GETSTATUS, DFU_CLRSTATUS, DFU_GETSTATE, DFU_ABORT = 1, 3, 4, 5, 6
OUT = 0x21   # host-to-device, class, interface
IN = 0xA1    # device-to-host, class, interface
STATES = {0: "appIDLE", 1: "appDETACH", 2: "dfuIDLE", 3: "dfuDNLOAD-SYNC",
          4: "dfuDNBUSY", 5: "dfuDNLOAD-IDLE", 6: "dfuMANIFEST-SYNC",
          7: "dfuMANIFEST", 8: "dfuMANIFEST-WAIT-RESET", 9: "dfuUPLOAD-IDLE",
          10: "dfuERROR"}
dfuIDLE, dfuDNLOAD_SYNC, dfuDNBUSY, dfuDNLOAD_IDLE, dfuERROR = 2, 3, 4, 5, 10
errFILE, errADDRESS, errNOTDONE = 2, 8, 9
STATUS = {0: "OK", 1: "errTARGET", 2: "errFILE", 3: "errWRITE", 4: "errERASE", 5: "errCHECK_ERASED",
          6: "errPROG", 7: "errVERIFY", 8: "errADDRESS", 9: "errNOTDONE", 10: "errFIRMWARE",
          15: "errSTALLEDPKT"}


def block0(magic, start, sp=0x20002000, entry=0x4001):
    """A 1024-byte block 0: vectors, a header at 0x94, 0xFF elsewhere."""
    b = bytearray(b"\xff" * 1024)
    struct.pack_into("<II", b, 0, sp, entry)
    struct.pack_into("<IHBBIIII", b, 0x94, magic, 0, start, 0, 0, 0, 0, 0)
    return bytes(b)


class Dfu:
    def __init__(self, dev, intf=0):
        self.dev, self.intf = dev, intf

    def getstatus(self):
        s = bytes(self.dev.ctrl_transfer(IN, DFU_GETSTATUS, 0, self.intf, 6, timeout=2000))
        return s[0], s[1] | s[2] << 8 | s[3] << 16, s[4]

    def to_idle(self):
        status, _, state = self.getstatus()
        if state == dfuERROR:
            self.dev.ctrl_transfer(OUT, DFU_CLRSTATUS, 0, self.intf, None, timeout=2000)
        elif state != dfuIDLE:
            self.dev.ctrl_transfer(OUT, DFU_ABORT, 0, self.intf, None, timeout=2000)
        return self.getstatus()[2] == dfuIDLE

    def dnload(self, block, data):
        """One DNLOAD; returns (accepted, status, state) after the device settled."""
        import usb.core
        accepted = True
        try:
            self.dev.ctrl_transfer(OUT, DFU_DNLOAD, block, self.intf, data, timeout=5000)
        except usb.core.USBError:
            accepted = False
        deadline = time.time() + 10
        while True:
            status, poll_ms, state = self.getstatus()
            if state not in (dfuDNLOAD_SYNC, dfuDNBUSY) or time.time() > deadline:
                return accepted, status, state
            time.sleep(max(poll_ms, 5) / 1000.0)


def refused(dfu, what, block, data, want_status):
    if not dfu.to_idle():
        print("INCONCLUSIVE: cannot bring the bootloader to dfuIDLE; re-plug and retry")
        sys.exit(3)
    accepted, status, state = dfu.dnload(block, data)
    ok = not accepted and state == dfuERROR and status == want_status
    print("  %-62s %s, status %s, state %s%s" % (
        what, "accepted" if accepted else "refused", STATUS.get(status, status),
        STATES.get(state, state), "" if ok or want_status is None
        else "   <-- expected refusal with %s" % STATUS.get(want_status, want_status)))
    dfu.to_idle()
    return ok, accepted, status


def erase_test(dfu):
    if not dfu.to_idle():
        print("INCONCLUSIVE: cannot bring the bootloader to dfuIDLE")
        return 3
    import usb.core
    t0 = time.time()
    try:
        dfu.dev.ctrl_transfer(OUT, DFU_DNLOAD, 0, dfu.intf, block0(0, 0), timeout=5000)
    except usb.core.USBError as e:
        print("FAIL: block 0 of a minimal page-16 program was refused (%s)" % e)
        return 1
    busy = 0
    while True:
        status, poll_ms, state = dfu.getstatus()
        if state != dfuDNBUSY and state != dfuDNLOAD_SYNC:
            break
        busy += state == dfuDNBUSY
        time.sleep(max(poll_ms, 1) / 1000.0)
        if time.time() - t0 > 30:
            break
    dt = time.time() - t0
    dfu.dev.ctrl_transfer(OUT, DFU_ABORT, 0, dfu.intf, None, timeout=2000)
    print("  erase: %d GETSTATUS answered dfuDNBUSY, %.2f s, then state %s status %s"
          % (busy, dt, STATES.get(state, state), STATUS.get(status, status)))
    print("  the download was aborted: nothing is bootable now; re-plug the key, it must "
          "come up in the bootloader")
    if state == dfuDNLOAD_IDLE and busy >= 56:
        print("OK: at least 56 erase steps before the first block was programmed")
        return 0
    print("FAIL: expected dfuDNLOAD-IDLE after at least 56 dfuDNBUSY answers")
    return 1


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--page", type=int, default=DEFAULT_PAGE,
                    help="flash page used by probe A (16..63, default %d); on upstream "
                         "Toboot this page gets erased" % DEFAULT_PAGE)
    ap.add_argument("--unmapped", action="store_true",
                    help="probe A with block 64 (past the end of flash) instead; see above")
    ap.add_argument("--erase-test", action="store_true",
                    help="toboot-strict 3.0: measure the full erase; DESTROYS the installed "
                         "firmware and its data")
    ap.add_argument("--vid", type=lambda x: int(x, 0), default=0x1209)
    ap.add_argument("--pid", type=lambda x: int(x, 0), default=0x70B1)
    ap.add_argument("--yes", action="store_true", help="do not ask for confirmation")
    a = ap.parse_args()

    if a.unmapped:
        block = 64
    else:
        if not 16 <= a.page <= 63:
            print("refusing: page %d is outside 16..63" % a.page)
            return 2
        block = a.page

    try:
        import usb.core
        import usb.util
    except ImportError:
        print("this script needs pyusb: pip install pyusb (and libusb-1.0)")
        return 2

    dev = usb.core.find(idVendor=a.vid, idProduct=a.pid)
    if dev is None:
        print("no device %04x:%04x found; is the Tomu in bootloader mode?" % (a.vid, a.pid))
        return 2
    try:
        dev.get_active_configuration()
    except usb.core.USBError:
        dev.set_configuration()
    try:
        product = usb.util.get_string(dev, dev.iProduct) or ""
    except (usb.core.USBError, ValueError) as e:
        product = ""
        print("cannot read the product string: %s" % e)
    if product.startswith(FORK_NAME + " ("):
        claimed = "toboot-strict 3.0 or later"
    elif FORK_NAME + ".1" in product:
        claimed = "toboot-strict.1"
    elif product.startswith("Tomu Bootloader"):
        claimed = "upstream Toboot"
    else:
        claimed = "unknown"
    print("device:  %04x:%04x  %s" % (a.vid, a.pid, product))
    print("         product string says: %s" % claimed)
    print("probe A: DFU_DNLOAD with block number %d as the first block" % block)
    if not a.unmapped:
        print("         on upstream Toboot this ERASES flash page %d (0x%04x-0x%04x)"
              % (block, block * 1024, block * 1024 + 1023))
    if a.erase_test:
        print("--erase-test: ERASES the whole application area (firmware and keys) on "
              "toboot-strict 3.0")
    if not a.yes:
        if input("continue? [y/N] ").strip().lower() not in ("y", "yes"):
            return 2

    try:
        usb.util.claim_interface(dev, 0)
    except usb.core.USBError:
        pass
    dfu = Dfu(dev)

    if not dfu.to_idle():
        print("INCONCLUSIVE: bootloader is not in dfuIDLE; re-plug and retry")
        return 3
    accepted, status, state = dfu.dnload(block, b"\xff" * 1024)
    dfu.to_idle()
    print("  %-62s %s, status %s, state %s" % (
        "A: first block %d" % block, "accepted" if accepted else "refused",
        STATUS.get(status, status), STATES.get(state, state)))
    if accepted:
        print("RESULT: upstream Toboot (VULNERABLE: accepts a download without block 0%s)"
              % ("; page %d has been erased" % block if not a.unmapped else ""))
        if claimed != "upstream Toboot":
            print("        although the product string says %s: investigate" % claimed)
        return 1

    _, _, st = refused(dfu, "B: block 0, Toboot V2 header naming page 64", 0,
                       block0(V2_MAGIC, 64), None)
    if st == errADDRESS:
        found = "toboot-strict.1"
    elif st == errFILE:
        found = "toboot-strict 3.0 or later"
    else:
        print("INCONCLUSIVE: probe B answered status %s" % STATUS.get(st, st))
        return 3
    print("RESULT: behaves like %s" % found)
    if found != claimed:
        print("        but the product string says %s: investigate" % claimed)
        return 1
    if found == "toboot-strict.1":
        return 0

    ok = all([
        refused(dfu, "block 0, toboot-strict header with start 16", 0,
                block0(STRICT_MAGIC, 16, entry=0x2001), errFILE)[0],
        refused(dfu, "block 0, Toboot V2 header naming page 8", 0,
                block0(V2_MAGIC, 8, entry=0x2001), errFILE)[0],
        refused(dfu, "block 0, stack pointer outside RAM", 0,
                block0(STRICT_MAGIC, 8, sp=0, entry=0x2001), errFILE)[0],
        refused(dfu, "zero-length DNLOAD without a download", 0, None, errNOTDONE)[0],
    ])
    print("%s: the toboot-strict 3.0 block-0 rules %s" % (
        "OK" if ok else "FAIL", "hold (nothing was written)" if ok else "do NOT hold"))
    if not ok:
        return 1
    if a.erase_test:
        if not a.yes and input("erase the application area now? [y/N] ").strip().lower() \
                not in ("y", "yes"):
            return 0
        return erase_test(dfu)
    return 0


if __name__ == "__main__":
    sys.exit(main())
