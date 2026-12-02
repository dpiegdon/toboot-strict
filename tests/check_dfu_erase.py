#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
"""Check whether the Toboot on a connected Tomu accepts a DFU download that
does not start with block 0 (the secure-erase bypass fixed in toboot-strict).

Run it with the Tomu in bootloader mode, right after plugging it in (no other
download in this bootloader session).

Default probe (writes flash on a vulnerable bootloader):
  One DFU_DNLOAD with block number PAGE and 1024 bytes of 0xFF, then the DFU
  status is read.
    OK          the bootloader rejected the request; nothing was written.
    VULNERABLE  the bootloader accepted it.  It has then ERASED flash page
                PAGE (address PAGE * 1024) and programmed it with 0xFF, i.e.
                that one page is now blank.  Nothing else is changed.
  The default PAGE is 51.  That assumes the layout of the security key
  firmware this fork was made for: application in pages 16..49, pages
  50..52 unused, storage in pages 53..63.  For any other firmware pick a page
  it does not use (check its linker map).  Pages below 16 and above 63 are
  refused.  A vulnerable bootloader adds the start page of a download made
  earlier in the same session to PAGE, hence the fresh session.

--unmapped (optional, does not write flash on either bootloader, but relies
  on unverified hardware behaviour):
  The DFU_DNLOAD uses block number 64, i.e. address 0x10000, just past the
  64 KiB flash.  toboot-strict rejects the request itself.  Upstream Toboot
  accepts it and only the flash controller refuses the erase of an address
  outside the flash (INVADDR).  That last step is how the EFM32HG reference
  manual describes the controller, but it has not been tried on a device.

The script also reads the USB product string; toboot-strict reports itself as
"Tomu Bootloader (N) <version>+toboot-strict.<revision>".

Requires python3 and pyusb (`pip install pyusb`, or the python3-usb /
python3-pyusb package) with libusb-1.0.  On Linux, access to the device
needs the usual udev rule for 1209:70b1 or root.
"""
import argparse
import sys
import time

DEFAULT_PAGE = 51
FORK_NAME = "toboot-strict"

DFU_DNLOAD, DFU_GETSTATUS, DFU_CLRSTATUS, DFU_GETSTATE, DFU_ABORT = 1, 3, 4, 5, 6
OUT = 0x21   # host-to-device, class, interface
IN = 0xA1    # device-to-host, class, interface
STATES = {0: "appIDLE", 1: "appDETACH", 2: "dfuIDLE", 3: "dfuDNLOAD-SYNC",
          4: "dfuDNBUSY", 5: "dfuDNLOAD-IDLE", 6: "dfuMANIFEST-SYNC",
          7: "dfuMANIFEST", 8: "dfuMANIFEST-WAIT-RESET", 9: "dfuUPLOAD-IDLE",
          10: "dfuERROR"}
dfuIDLE, dfuDNLOAD_SYNC, dfuDNBUSY, dfuDNLOAD_IDLE, dfuERROR = 2, 3, 4, 5, 10


def getstatus(dev, intf):
    s = bytes(dev.ctrl_transfer(IN, DFU_GETSTATUS, 0, intf, 6, timeout=2000))
    return s[0], s[1] | s[2] << 8 | s[3] << 16, s[4]


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--page", type=int, default=DEFAULT_PAGE,
                    help="flash page used as the probe (16..63, default %d); on a "
                         "vulnerable bootloader this page gets erased" % DEFAULT_PAGE)
    ap.add_argument("--unmapped", action="store_true",
                    help="probe with block 64 (past the end of flash) instead; see above")
    ap.add_argument("--vid", type=lambda x: int(x, 0), default=0x1209)
    ap.add_argument("--pid", type=lambda x: int(x, 0), default=0x70B1)
    ap.add_argument("--yes", action="store_true", help="do not ask for confirmation")
    a = ap.parse_args()

    if a.unmapped:
        block = 64
    else:
        if not 16 <= a.page <= 63:
            print("refusing: page %d is outside 16..63 (pages below 16 hold Toboot or "
                  "the area right after it)" % a.page)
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
    strict = FORK_NAME in product
    print("device:  %04x:%04x  %s" % (a.vid, a.pid, product))
    print("         %s" % ("identifies itself as %s" % FORK_NAME if strict
                           else "does not identify itself as %s" % FORK_NAME))
    print("probe:   one DFU_DNLOAD, block number %d, 1024 bytes of 0xFF" % block)
    if a.unmapped:
        print("         (address 0x10000, outside the flash; no flash write expected)")
    else:
        print("         on a VULNERABLE bootloader this erases flash page %d (0x%04x-0x%04x)"
              % (block, block * 1024, block * 1024 + 1023))
    if not a.yes:
        if input("continue? [y/N] ").strip().lower() not in ("y", "yes"):
            return 2

    intf = 0
    try:
        usb.util.claim_interface(dev, intf)
    except usb.core.USBError:
        pass

    # Bring the bootloader to dfuIDLE without starting anything.
    status, _, state = getstatus(dev, intf)
    if state == dfuERROR:
        dev.ctrl_transfer(OUT, DFU_CLRSTATUS, 0, intf, None, timeout=2000)
    elif state != dfuIDLE:
        dev.ctrl_transfer(OUT, DFU_ABORT, 0, intf, None, timeout=2000)
    status, _, state = getstatus(dev, intf)
    if state != dfuIDLE:
        print("INCONCLUSIVE: bootloader is in state %s, not dfuIDLE; re-plug and retry"
              % STATES.get(state, state))
        return 3

    accepted = True
    try:
        dev.ctrl_transfer(OUT, DFU_DNLOAD, block, intf, b"\xff" * 1024, timeout=5000)
    except usb.core.USBError as e:
        accepted = False
        print("         DNLOAD stalled (%s)" % e)

    deadline = time.time() + 10
    while True:
        status, poll_ms, state = getstatus(dev, intf)
        if state not in (dfuDNLOAD_SYNC, dfuDNBUSY) or time.time() > deadline:
            break
        time.sleep(max(poll_ms, 5) / 1000.0)
    print("         DNLOAD %s; then status %d, state %s"
          % ("accepted" if accepted else "rejected", status, STATES.get(state, state)))
    # Leave the bootloader idle again.
    if state == dfuERROR:
        dev.ctrl_transfer(OUT, DFU_CLRSTATUS, 0, intf, None, timeout=2000)
    elif state != dfuIDLE:
        dev.ctrl_transfer(OUT, DFU_ABORT, 0, intf, None, timeout=2000)

    if accepted:
        what = ("page %d has been erased" % block) if not a.unmapped else \
               "the flash controller then refused the address"
        print("VULNERABLE: bootloader accepted a download starting at block %d (%s)"
              % (block, what))
        if strict:
            print("            although its product string says %s: investigate" % FORK_NAME)
        return 1
    if state == dfuERROR:
        print("OK: rejected (a download must start at block 0)%s"
              % ("; this is %s" % FORK_NAME if strict else
                 "; but the product string does not say %s" % FORK_NAME))
        return 0
    print("INCONCLUSIVE: DNLOAD rejected, final state %s" % STATES.get(state, state))
    return 3


if __name__ == "__main__":
    sys.exit(main())
