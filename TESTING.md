<!--
SPDX-License-Identifier: GPL-3.0-or-later
Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
-->

# toboot-strict: testing

## On the PC

    make test       # needs gcc with ASan/UBSan and make
    make release    # runs the tests again and checks the release images

`make test` builds the real `src/dfu.c` and `src/toboot.c` for the host, against a simulated
EFM32 flash controller and 64 KiB of NOR flash ([tests/host/](tests/host/)), and drives them
through the same entry points the USB code uses. Each bootloader session runs in its own process,
so a power cut can be simulated after any USB request and at any flash operation. A page whose
erase was cut is left erased, unchanged, with every byte ORed with a random byte, or with each bit
set independently with a small probability (an erase that has barely started: most of the page,
header included, is still there); a word whose write was cut keeps some of its old bits.

An oracle checks, independently of the bootloader's own state, at every flash operation and every
power cut:

* **I1** no word is programmed while any page of the application area holds data from before the
  current download;
* **I2** nothing below page 8 is ever erased or programmed;
* **I3** if anything is bootable, the application area is exactly the original content or a
  download the host completed;
* **I4** only erased words are programmed (apart from the invalidation: 0 over 0x2000 and 0x2094
  before the first erase);
* **I5** the commit word is only programmed after the device accepted a zero-length DNLOAD of the
  current download;
* **I6** no word is programmed with 0xFFFFFFFF, and none twice between two erases (apart from the
  invalidation).

The tests cover complete downloads of all sizes and both kinds of program, refused block 0 (every
rule), out-of-sequence and huge block numbers, restarts after abort/error/CLRSTATUS, requests
after a completed download, aborts in the middle of the erase, early zero-length DNLOADs,
interleaved and oversized packets, failing erases and programs, the polling of the erase, a power
cut at every flash operation and before every request of a download, the boot rules on hand-made
flash contents, a page-8 program whose page 16 looks like a program, this release's updater and
(if a clone of upstream lies next to this repository) upstream's prebuilt updater, and randomised
request sequences with power cuts (`TOBOOT_TEST_ITERATIONS` and `TOBOOT_TEST_SEED` control these).

The same tests then run against upstream's `dfu.c` and against toboot-strict.1, kept in
[tests/host/variants/](tests/host/variants/); both must fail. That README lists which tests fail
on which and why.

`make release` also runs [tools/verify_release.py](tools/verify_release.py), which checks the
bootloader's size and product string, that the updater is linked at 0x4000 with a Toboot V2
header naming page 16, that it carries a byte-identical copy of the bootloader with the right
length and xxHash and passes the updater's own checks, and the DFU suffix.

## Checking a key

With the key in bootloader mode and freshly plugged in:

    python3 tests/hw/check_dfu_erase.py

It needs pyusb (`pip install pyusb`) and libusb-1.0. It reads the product string and sends
requests that toboot-strict refuses without writing anything; on toboot-strict.2 it must end
with `OK: the toboot-strict.2 block-0 rules hold`. On *upstream* Toboot its first probe is
accepted and **erases flash page 51** (`--page P` to choose another, `--unmapped` for an
unverified variant that writes nothing); run it there only as a demonstration.
`--erase-test` additionally measures the full erase on toboot-strict.2: it **erases the whole
application area** and leaves nothing bootable.

## Hardware test plan

For a new build of the bootloader. Use one expendable key, with an SWD probe ready
([openocd/](openocd/)): a bootloader that does not work can only be replaced through SWD. Each
step is less destructive than the next, and a problem should show at the earliest possible step.
**Stop** at the first unexpected result and keep the key as it is for analysis.


1. **Before.** Note the product string (`dfu-util -l`). Have `release/toboot-strict-boosted.dfu`
   (checksum compared), dfu-util, python3 with pyusb, and the firmware images at hand.
2. **Install the bootloader** (destroys the installed firmware and its keys), as in
   the README ("Installing or updating the bootloader"). Expected: dfu-util completes the download (an error at the
   very end is normal), the LEDs blink within about two seconds, `dfu-util -l` shows
   `toboot-strict (1) v2.0-rc7+toboot-strict.2`. **Stop** if the key does not enumerate at all
   (bricked: SWD), or still shows the old string after a re-plug. The old string with reason 2
   (`... (2) ...`) means the updater started three times and refused to write each time (its
   checks of the image or of the watchdog failed): the old bootloader is intact and the updater
   is still installed; report it.
3. **Rules, writing nothing:** `python3 tests/hw/check_dfu_erase.py`. Expected: probe A refused,
   "behaves like toboot-strict.2", "OK: the toboot-strict.2 block-0 rules hold". **Stop** on
   anything else.
4. **Erase timing:** `python3 tests/hw/check_dfu_erase.py --erase-test`. Expected: at least 56
   GETSTATUS answered dfuDNBUSY, about 1.1 to 1.6 s in total (56 page erases of about 20 ms
   plus USB). **Stop** if it takes over 3 s, if the device drops off the bus during the erase
   (a watchdog reset), or if fewer than 56 busy answers are counted.
5. **Nothing bootable after an aborted download:** re-plug without shorting the pads. Expected:
   the bootloader again, reason 5. **Stop** if anything else starts.
6. **Program timing and a page-16 program:** install a small ordinary Tomu program linked at
   0x4000 (for example a blink sample) with `time dfu-util -D sample.dfu`. Expected: about 1.2 s
   of erase plus a few milliseconds per 1 KiB block, and the program starts right after dfu-util
   finishes (the reset after a download is not a power-on). **Stop** if a few blocks take
   seconds (each word write would be stalling: report the timing), or if the program does not
   start.
7. **The firmware (page-8 program):** `time dfu-util -D` the tomu-fido2 image. Expected: about
   1.2 s of erase plus well under 2 s for the blocks; the firmware starts; its hardware test
   passes. **Stop** otherwise.
8. **Interrupted download:** start `dfu-util -D` with the firmware again and unplug the key while
   blocks are being sent (after the erase, when the progress bar moves). Re-plug: the bootloader
   must come up, not the firmware. Then install the firmware completely: it must work.
9. **Abort during the erase:** start `dfu-util -D`, press Ctrl-C within the first second (during
   the erase), and run the same command again: it must complete (if it reports an error first,
   run it once more; a second failure is a **stop**).
10. **Self-update:** install `toboot-strict-boosted.dfu` again on toboot-strict.2. Expected: as
    in step 2. Then reinstall the firmware.
11. Optional, only on a key you can recover through SWD: go back to upstream Toboot (see the README)
    and forward again.
