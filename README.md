# toboot-strict: a DFU bootloader for the Tomu that erases everything before it installs anything

toboot-strict is a DFU bootloader for the [EFM32HG Tomu board](https://github.com/im-tomu/tomu-hardware)
(and the other boards Toboot supports). It supports easy, driver-free firmware updates.

**Origin.** toboot-strict is a fork of [Toboot](https://github.com/im-tomu/toboot) by Sean Cross
and contributors, taken at commit `a0b00ae` (master after the v2.0-rc7 release). It keeps
Toboot's USB interface (DFU, USB IDs 1209:70b1), its ways of entering the bootloader and its
boot token, and it still installs ordinary Toboot applications. It replaces Toboot's rules for
where programs go and what is erased with a fixed layout and one rule: **every download erases
the whole application area before anything is written.** It is meant for keys that keep secrets
in flash, such as the tomu-fido2 security-key firmware. Everything in this
README up to "Using Toboot" is specific to this fork; the rest is upstream's documentation with
small corrections. The interface for applications is specified in [API.md](API.md).

## Compatibility: read this first

Version 2 of toboot-strict (`v2.0-rc7+toboot-strict.2`) is **not a drop-in replacement for
Toboot**:

* **Ordinary Toboot applications work**: those linked at 0x4000 (page 16) with a Toboot V2
  header (start 16), a V1 header naming page 16, or no header at all. That covers the usual Tomu
  samples, applications built for the AN0042 serial bootloader, and the updater ("booster")
  images of upstream Toboot and of this fork.
* **Applications linked anywhere else do not**: a Toboot header naming another page, or a V1
  header naming another page, is refused.
* **New applications** (such as tomu-fido2) are linked at 0x2000 (page 8) and carry a header with
  the toboot-strict magic `0x57C7B002` instead of Toboot's `0x907070B2`. Upstream Toboot and
  toboot-strict.1 do not recognise that magic, and toboot-strict does not accept a Toboot header
  at page 8, so the two kinds of image cannot be installed on the wrong bootloader by mistake (see
  [what upstream does with such an image](#images-for-toboot-strict-on-upstream-toboot)).
* **Only one program is in flash.** There is no selection among several programs, no generation
  counter and no scanning of flash for headers.
* **Nothing survives a download.** Erase masks in headers are ignored; every download erases
  pages 8 to 63, whatever is installed. An application that keeps data in flash (keys,
  settings, counters) loses it at every update, by design. Back up what you need first.

The bootloader keeps Toboot's USB IDs (1209:70b1) deliberately, so that existing udev rules and
`dfu-util -d 1209:70b1` command lines keep working. Images are told apart by the header magic and
start page, not by the USB IDs. The USB product string tells the bootloaders apart:
`toboot-strict (N) v2.0-rc7+toboot-strict.2` (N is the entry reason, see API.md) instead of upstream's
`Tomu Bootloader (N) v2.0-rc7`.

## Why: the threat model

A security key keeps secrets in flash and relies on the bootloader to erase them before any
other firmware can be installed: otherwise new firmware could simply read them out. The attacker
has physical access to the key and can enter the bootloader (short the pads at power-up, or any
other entry condition listed under [Entering Toboot](#entering-toboot)). They can send arbitrary
USB control requests and remove power at any moment. Through the application's normal interface
they can make it store data of their choice in flash. Their goal is to read the secrets, or to
change them (for example reset a PIN retry counter), without the erase.

Out of scope: reading flash through SWD (the application must lock the debug interface; the
bootloader does not), fault injection and invasive attacks.

Upstream Toboot erases only the pages an application names in an "erase mask" in its header, and
lets a host skip even that in several ways (a download not starting with block 0 writes any page
without erasing anything; a header planted in application data replaces the mask; the order of
the erase can be exploited with a power cut; RAM of the previous application survives). Version 1
of this fork fixed those while keeping Toboot's conventions: headers on any page, the union of all
erase masks, header pages erased last, generation numbers deciding what boots. Those conventions
were where the complexity, and most of the findings, came from. Version 2 drops them. The analysis
of version 1 and upstream is kept in the git history (README of `v2.0-rc7+toboot-strict.1`) and in
[CHANGELOG.md](CHANGELOG.md).

## The rules (version 2)

The full specification is [API.md](API.md). In short:

* **Layout.** Pages 0 to 7 (8 KiB) belong to the bootloader; DFU never writes them. Pages 8 to 63
  are the application area. A program starts either at page 8 (toboot-strict header) or at page
  16 (Toboot program).
* **Block 0 decides.** A download must start with block 0 and continue with blocks 1, 2, ...
  Block 0 must be a page-8 program (toboot-strict magic, start 8) or a page-16 program (Toboot V2
  header with start 16, V1 header naming page 16, or no header), with an initial stack pointer in
  RAM and a reset vector in the application area. Anything else is refused (DFU status errFILE)
  before anything is erased.
* **Every download erases everything.** Once block 0 is accepted, the installed program is made
  unbootable (0 is programmed over the two places a commit word can be, see below), then pages 8
  to 63 are erased, page 8 first, one page per DFU_GETSTATUS (the host keeps polling; the device
  answers dfuDNBUSY; each step takes one page erase time, about 20 ms), and each page is checked
  blank. Only then is anything programmed, and words of value 0xFFFFFFFF never are. This holds for every download:
  the first one, one restarted after an error or abort, one after a completed download. The erase
  state lives in RAM: after a reset, a new download erases everything again.
* **Only a complete download is bootable.** One word, the "commit word", is written last, and
  only when the download is complete: for a page-8 program the magic of its header (at 0x2094),
  for a page-16 program a marker (`0x5167B016`) in the first word of page 8 (0x2000), which no
  page-16 program covers. Without it nothing is started. A partly written commit word (the
  final value with some bits still 1, as a power cut during the write can leave it) is not the
  value either, so it is never mistaken for one.
  "Complete" means: the host sent a zero-length DFU_DNLOAD after the last block, while the device
  was in dfuDNLOAD_IDLE (every block received and written), and then a DFU_GETSTATUS, which writes
  the commit word. dfu-util does exactly that. A download that ends any other way (error, abort,
  reset, power cut, a zero-length DNLOAD at another moment) leaves an application area without a
  commit word: the key stays in the bootloader, and the next download erases everything again.
* **Boot decision.** If page 8 holds a page-8 program (valid header with correct hash, sane
  vectors), it is started. Otherwise, if the first word of page 8 is the page-16 marker and page
  16 holds a page-16 program, that is started, with the configuration flags of its header (V1 and
  legacy programs get upstream's defaults). Otherwise the key stays in the bootloader. The other
  reasons to stay in the bootloader are unchanged (pads shorted at power-up unless the program
  locks that out, boot token, three failed boots, power-on without the autorun flag).
* **No read-back.** There is no DFU upload.
* **RAM.** At every reset the bootloader clears all RAM it does not use (since version 1).

### Power cuts

The key is unusable without an SWD probe only if the bootloader itself is damaged; DFU never
writes pages 0 to 7, so that can only happen while an updater rewrites them (below). For a
download:

| Power cut ... | State afterwards | Key comes back up in |
|---|---|---|
| before block 0 is accepted, or after a refused block 0 | unchanged | the installed program (or the bootloader) |
| after block 0 is accepted, before the first GETSTATUS | unchanged | the installed program (or the bootloader) |
| while 0 is programmed over the installed program's commit word (written first) | that word is unchanged, 0, or has some of its bits cleared; nothing else has changed | the old program only if the word is unchanged (the state before the download), otherwise the bootloader |
| while 0 is programmed over the other word (a page-8 program's stack pointer) | the commit word is 0 already | the bootloader |
| during the erase of page 8 or of any later page | the installed program's commit word is 0; the page being erased is partly erased | the bootloader (see the note below) |
| while blocks are written | no commit word | the bootloader |
| after the zero-length DNLOAD, before the commit word is written | no commit word | the bootloader |
| while the commit word is written | everything else of the new program is written; the word is still erased, partly written (not the magic or the marker), or complete | the bootloader, unless the write completed; then the complete new program |
| after the commit word | complete new program | the new program |

Note on the erase rows: an interrupted erase sets bits to 1, so in principle it could turn the
cleared commit word (0) back into exactly the magic or the marker. With each bit set
independently, that needs exactly the 14 one-bits of the pattern set and its 18 zero-bits left.
For the marker the page-16 program it unlocks is still intact while page 8 is erased, so that is
the whole requirement: at most about 3 in 10^10 per cut erase in the worst case of that model.
For the magic, the rest of page 8's header (with its hash) and its vectors would also have to
survive unchanged, which makes it far less likely still. A real erase does not set bits
independently; these numbers only show the order of magnitude.

A page-8 program's bytes at 0x4000 are never looked at unless the marker is at 0x2000, and the
marker is written only as the last word of a complete page-16 download, after a full erase. So an
interrupted download of a page-8 program can never be started "at page 16", whatever its bytes
there look like. The first word of a page-8 program is its initial stack pointer, which must lie in RAM (block 0
is refused otherwise), so it is never the marker; and a firmware cannot turn it into the marker
by clearing bits (flash bits can only be cleared without an erase): the marker has bits set (30
and 28) that no RAM address has.

### Updating the bootloader itself

The bootloader cannot rewrite itself. An updater ("booster", [booster/](booster/)) is installed
like any program; when it runs, it checks the bootloader image it carries (size, vectors, xxHash),
erases pages 0 to 7, writes the new bootloader, erases its own first page and resets into the new
bootloader. The updater of this fork is a page-16 program, so **the same file installs toboot-
strict on upstream Toboot, on toboot-strict.1 and on toboot-strict.2**. A power cut while it
rewrites pages 0 to 7 (well under a second) leaves a key that needs an SWD probe. A power cut
after that but before it erased its own first page leaves the new bootloader with the updater
still installed; the bootloader stays in DFU mode at power-on (the updater does not set the
autorun flag), and if the updater is started later it writes the same image again. Installing
an application replaces it.

### Images for toboot-strict on upstream Toboot

What upstream Toboot and toboot-strict.1 do with an image built for toboot-strict.2 (linked at
0x2000, toboot-strict magic), read from their source and checked in the host simulation: they do
not recognise the magic, so they treat it as a legacy program and load it at page 16 (0x4000), 8
KiB above where it was linked. Its reset vector (somewhere above 0x2000) passes their sanity check,
so after a reset that is not a power-on they jump to that address, which is not inside the
misplaced image if the reset handler lies below 0x4000; there they find erased flash (or whatever
an earlier program left there), fault, and after three failed boots stay in the bootloader. A
fault is handled through the misplaced image's own vector table, so "never started" also needs
all its exception and interrupt vectors to point below 0x4000 (or be 0). If an application's reset
handler lies at or above 0x4000, upstream jumps into the misplaced image at the wrong offset and
executes unrelated code of it. A full 56 KiB image does not even fit: they write blocks 0 to 47
into pages 16 to 63 and refuse block 48 with errADDRESS (upstream because the flash controller
refuses the address, toboot-strict.1 by its range check); what was written stays. API.md therefore requires page-8 applications to keep their reset
entry below 0x4000.

## Known limitations

* Erase masks and generation numbers are ignored; applications can no longer keep data across an
  update, and only one program can be installed.
* Page-16 programs must not erase or rewrite page 8 (0x2000 to 0x23FF): the marker there is what
  makes them bootable. Toboot's old API (API-1.0.md) allowed using the space between 0x2000 and
  0x4000; with toboot-strict an application that erases page 8 is no longer started.
* The bootloader can still be entered by the boot token in RAM (even with `lock_entry`), after
  three failed boots (`boot_count` at 0x20000004 must be cleared by the application), when no
  program is installed, and at every power-on unless the application sets
  `TOBOOT_CONFIG_FLAG_AUTORUN`. This is harmless for the secrets: the only thing the bootloader
  allows is a download, and that erases them first.
* An interrupted page erase leaves most bits as they were. That is why the installed program is
  invalidated (0 over its commit word) before page 8 is erased: without that step, a power cut
  early in that erase could start the old program with its first page damaged and its data
  intact. The step needs a second write to that word (allowed: each flash word may be written
  twice between erases); a power cut in the middle of it and a retry by the next download can
  make it a third one, on a page that is erased right afterwards.

## Versions

The version shown to users is defined in [version.mk](version.mk) and does not depend on git tags,
so every clone and tarball builds the same string:

    <upstream base>+<fork name>.<fork revision>    e.g.  v2.0-rc7+toboot-strict.2

It appears in the USB product string after the fork's name and the bootloader-entry reason:

    toboot-strict (4) v2.0-rc7+toboot-strict.2

Version 1 showed `Tomu Bootloader (4) v2.0-rc7+toboot-strict.1`, upstream shows
`Tomu Bootloader (4) v2.0-rc7`. Bump `TOBOOT_REVISION` for every release of this fork, and change
`TOBOOT_BASE` when rebasing onto a newer upstream release. The name `toboot-strict` is set in one
place (`TOBOOT_NAME`) and is used for the product string and the release file names.

## Building and testing

    make test       # host-side unit tests (needs gcc with ASan/UBSan and make; no git)
    make release    # needs arm-none-eabi-gcc, dfu-suffix (from dfu-util) and python3

`make test` builds the real `toboot/dfu.c` and `toboot/toboot.c` for the host, against a simulated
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

`make release` writes to `release/` (not tracked by git):

| File | What |
|---|---|
| `toboot-strict.bin` / `.elf` / `.ihex` | the bootloader itself, for SWD/OpenOCD installation |
| `toboot-strict-boosted.dfu` | self-installing updater, for `dfu-util -D` on upstream Toboot, toboot-strict.1 or toboot-strict.2 |
| `toboot-strict-boosted.bin` | the same without DFU suffix (also for the AN0042 serial bootloader) |
| `SHA256SUMS`, `LICENSE`, `LICENSES.md`, `LICENSES/` | checksums and license texts |

The build is reproducible: the same sources and toolchain give the same files, ELF included,
wherever the tree is checked out. The link fails if the bootloader does not fit into pages 0 to 7
or leaves less than 512 bytes of RAM for its stack. `make release` also runs the host tests again
(they then download the new updater too) and [tests/verify_release.py](tests/verify_release.py),
which checks the bootloader's size and product string, that the updater is linked at 0x4000 with a
Toboot V2 header naming page 16 (accepted by toboot-strict.2 as a page-16 program), that it
carries a byte-identical copy of the bootloader with the right length and xxHash and passes the
updater's own checks, and the DFU suffix.

Release binaries are meant to be published as release assets, alongside the source tag, rather
than committed.

## Installing or updating toboot-strict.2

> **Risk.** Version 2 has been tested on one Tomu only (2026-12-03): update from toboot-strict.1,
> `tests/check_dfu_erase.py` with `--erase-test`, start in the bootloader with nothing installed,
> installing and running tomu-fido2 with its hardware test. Not yet tried on hardware: the update
> from upstream Toboot and from version 2 itself, interrupted downloads, programs at page 16 and
> the way back to upstream. A failed
> or interrupted bootloader update leaves the key unusable until it is reflashed through SWD (see
> [openocd/](openocd/)). Try it on one expendable key first, with an SWD probe at hand.
>
> **The update erases the key.** Installing the updater erases the whole application area on
> toboot-strict (and the installed application's erase mask on upstream Toboot): the application
> and everything it stored (FIDO credentials, keys) are gone. Re-install and re-register it
> afterwards.

The same file works whatever Toboot is installed (upstream, toboot-strict.1, toboot-strict.2):

1. Build (`make release`) or download `toboot-strict-boosted.dfu` and compare its checksum with
   `SHA256SUMS`.
2. Enter the bootloader: short the two outer pads while plugging the key in (see below).
   `dfu-util -l` (or `dmesg`) shows the current version, for example
   `Tomu Bootloader (5) v2.0-rc7` (upstream) or `Tomu Bootloader (5) v2.0-rc7+toboot-strict.1`.
   (The number is the entry reason: 5 at power-on when the installed program does not set the
   autorun flag, and also when no program is installed, even with the pads shorted; 4 for the
   pads when the program sets autorun. See API.md for all reasons.)
3. Install the updater:

       dfu-util -d 1209:70b1 -D release/toboot-strict-boosted.dfu

   On toboot-strict.2 this takes a little over a second longer than on upstream: the bootloader
   erases the whole application area first. dfu-util may report an error at the very end when
   the device resets; that is expected.
4. The key reboots into the updater. It checks the embedded image, rewrites pages 0 to 7, erases
   its own first page and resets into the new bootloader (LEDs blink). This takes about a
   second. **Do not unplug the key until the LEDs blink.** That moment is the only point where a
   power loss can brick it.
5. Confirm: `dfu-util -l` and `dmesg` must now show `toboot-strict (1) v2.0-rc7+toboot-strict.2`
   (the number in parentheses is the entry reason and may differ).
6. Optionally check the rules on the device, with the key in bootloader mode and freshly plugged
   in:

       python3 tests/check_dfu_erase.py

   It needs pyusb (`pip install pyusb`) and libusb-1.0. It reads the product string and sends
   requests that toboot-strict refuses without writing anything; on toboot-strict.2 it must end
   with `OK: the toboot-strict.2 block-0 rules hold`. On *upstream* Toboot its first probe is
   accepted and **erases flash page 51** (`--page P` to choose another, `--unmapped` for an
   unverified variant that writes nothing); run it there only as a demonstration.
   `--erase-test` additionally measures the full erase on toboot-strict.2: it **erases the whole
   application area** and leaves nothing bootable, so only use it before installing your
   firmware.
7. Install your application with `dfu-util -D`. For a first key, follow the
   [hardware test plan](#hardware-test-plan-for-version-2) instead of steps 5 to 7.

## Hardware test plan for version 2

Steps 2 to 5 and 7 (without its timing) have passed on one Tomu (2026-12-03, update from
toboot-strict.1); the others
have not been tried. Test a new key, or a new build, on one expendable key, with an SWD probe ready
([openocd/](openocd/)), in this order: each step is less destructive than the next, and a
problem should show at the earliest possible step. **Stop** at the first unexpected result and
keep the key as it is for analysis.

1. **Before.** Note the product string (`dfu-util -l`). Have `release/toboot-strict-boosted.dfu`
   (checksum compared), dfu-util, python3 with pyusb, and the firmware images at hand.
2. **Install the bootloader** (destroys the installed firmware and its keys), as in
   "Installing or updating" above. Expected: dfu-util completes the download (an error at the
   very end is normal), the LEDs blink within about two seconds, `dfu-util -l` shows
   `toboot-strict (1) v2.0-rc7+toboot-strict.2`. **Stop** if the key does not enumerate at all
   (bricked: SWD), or still shows the old string after a re-plug. The old string with reason 2
   (`... (2) ...`) means the updater started three times and refused to write each time (its
   checks of the image or of the watchdog failed): the old bootloader is intact and the updater
   is still installed; report it.
3. **Rules, writing nothing:** `python3 tests/check_dfu_erase.py`. Expected: probe A refused,
   "behaves like toboot-strict.2", "OK: the toboot-strict.2 block-0 rules hold". **Stop** on
   anything else.
4. **Erase timing:** `python3 tests/check_dfu_erase.py --erase-test`. Expected: at least 56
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
11. Optional, only on a key you can recover through SWD: go back to upstream Toboot (next section)
    and forward again.

## Going back to upstream Toboot

To run applications that toboot-strict.2 does not accept again, install upstream Toboot with
**upstream's own updater**, `prebuilt/toboot-boosted.dfu` from upstream's repository (tag
v2.0-rc7 or commit `a0b00ae`), the same way: `dfu-util -d 1209:70b1 -D toboot-boosted.dfu`.
It is a page-16 program, so toboot-strict.2 accepts it.

* Downloading it **erases the whole application area** (pages 8 to 63): the installed application
  and all its data are gone.
* The updater then rewrites the bootloader pages with upstream Toboot and resets. The key comes up
  as `Tomu Bootloader (N) v2.0-rc7`, with no application installed; install your old firmware with
  `dfu-util -D` as usual. The marker word toboot-strict left at 0x2000 does not matter to upstream.
* The host simulation checks that toboot-strict.2 accepts upstream's prebuilt updater, erases
  the application area and would start it (if a clone of upstream lies next to this repository).
  What the updater then does was checked by reading its source. **This has not been tried on
  hardware.** Upstream's bootloader brings back upstream's vulnerabilities, which matter if the
  key keeps secrets.
* Going back to toboot-strict.1 works the same way with that version's
  `toboot-strict-boosted.dfu` (build it from the `v2.0-rc7+toboot-strict.1` commit), also
  untested.

## Using Toboot

When you insert Tomu, Toboot runs by default.  Some programs (such as the u2f code) set the `TOBOOT_CONFIG_FLAG_AUTORUN` flag, and start running immediately.  To enter Toboot on these devices, short out the two outer pins with tweezers as you insert Tomu:

![Force Entry](media/toboot-force.jpg "Force entry into Toboot")

When Toboot runs, the lights will flash like this:

![Toboot Pattern](media/toboot-mode.gif?raw=true "Toboot Pattern")

You should install dfu-util.  Linux users can find it in your package manager.  Mac users can use Homebrew.  Windows binaries are available from the dfu-util project (see [bin/](./bin)).  Chrome users can use a [web version](https://devanlai.github.io/webdfu/dfu-util/) (but Linux users should make sure the udev permissions are set up correctly first.)

You can show a list of detected devices with `dfu-util --list`.  You can load a new program image with `dfu-util --download`.

## Toboot API

While Toboot supports jumping straight to code, it is also possible to take advantage of more advanced features such as secure sectors and automatic program booting.  This requires setting up a configuration struct located at the correct offset.

More information on the Toboot API is available in [API.md](API.md). (toboot-strict: API.md now specifies this fork's interface; erase masks ("secure sectors") are ignored, see above.)

The API is specified in [toboot-api.h](toboot/toboot-api.h).

## Watchdog Timer

**Toboot Sets the Watchdog Timer**.  Your program **will** reboot if the watchdog timer isn't cleared within a few tens of milliseconds.  This is to ensure the code returns to the bootloader if you accidentally do something like flash an MP3 file, or try to program the .ihex version.

A quick-and-dirty way to do this is to put the following at the start of your program:

````c++
*(uint32_t *)0x40088000UL = 0;
````

Of course, it's better to actually use a Watchdog driver and keep the watchdog fed normally.  But this will at least get you going.

## Entering Toboot

**By default, Toboot will always run when a board is powered on**.  To automatically run your program at poweron, create a valid Toboot V2.0 header and set `TOBOOT_CONFIG_FLAG_AUTORUN`.  This was done to make it easy to develop software, because all you need to do to load new firmware is to unplug Tomu and plug it back in.

There are several reasons why a user might end up in Toboot:

1. The config value doesn't have `TOBOOT_CONFIG_FLAG_AUTORUN` set, and the board has just been powered on.
1. There is no main application loaded.  This can happen if you've erased the flash, or if you've loaded an invalid binary.  The program's start address must be in flash, and the stack pointer must be in RAM.  (toboot-strict: also after a download that was not completed; see [API.md](API.md).)
1. The board has failed to finish booting three times in a row.  This can happen if you've loaded an invalid program, or if you haven't cleared the watchdog timer.
1. The magic value `0x74624346` is stored in the boot token area, at RAM address 0x20000000.
1. The user shorts the two outer pads together when they apply power AND the program has NOT set TOBOOT_LOCKOUT_MAGIC.

## Installing or Upgrading Toboot

If you have an old toboot that isn't booting after you flashed code, make sure to short pins 1 and 4 as shown above, before plugging tomu in.

(toboot-strict: see [Installing or updating toboot-strict.2](#installing-or-updating-toboot-strict2) above. Upstream's prebuilt files mentioned in its original instructions were removed from this fork; build the images with `make release` or take them from a release.)

To install Toboot on a device that runs the legacy AN0042 serial bootloader, load the `boosted` image (`release/toboot-strict-boosted.bin`) with that bootloader. On a device that already runs Toboot, load `release/toboot-strict-boosted.dfu` with `dfu-util -D`.

Toboot is unable to reflash itself.  This is to prevent partial updates from corrupting the firmware.  Instead, a support program is appended to the start of Toboot, and the entire thing is uploaded as one chunk.

## Building Toboot

Toboot is designed to be simple to build.  Ensure you have an ARM toolchain installed such as the [official one from ARM](https://developer.arm.com/open-source/gnu-toolchain/gnu-rm), as well as `make`.  Then simply build:

````sh
cd toboot/
make
````

## Creating Updates

Toboot is not allowed to overwrite intself, to prevent partial updates from making a board unusable.

The `Booster` program is used to update or install Toboot.  The source code is located in the [booster/](./booster) directory.  Use `make-booster` to wrap toboot.bin in a booster app, and flash the resulting image using dfu-util:

````sh
cd ../booster/
make
gcc make-booster.c -o make-booster
./make-booster ../toboot/toboot.bin toboot-booster.bin
cp toboot-booster.bin toboot-booster.dfu
dfu-suffix --pid 0x70b1 --vid 0x1209 --add toboot-booster.dfu
````

You can then flash the resulting `toboot-booster.dfu` using dfu-util, or using the legacy serial uploader to flash `toboot-booster.bin`:

`dfu-util -d 1209:70b1 -D toboot-booster.dfu`

## Flashing onto a new Tomu

Brand-new Tomus will not have Toboot installed.  Instead, they might have the SiLabs `AN0042` bootloader.  

The recommend way to load the bootloader onto a Tomu board is using a Raspberry Pi with
[OpenOCD](http://openocd.org/). Instructions for doing this can be found in the
[openocd](openocd) directory. You need OpenOCD **version 0.10.0 or later** to
have EFM32HG support.

Tomu can be powered using the 3.3V pin, so you can create a sort of "programming wand" by bringing 3.3V, GND, SCK, and SIO out to a 0.1" header, running openocd in a loop, and touching the programming pins on the side of a Tomu board.  The process only takes a few seconds, so contact doesn't have to be great.

## Legacy Bootloader

SiLabs AN0042 was the original bootloader.  It requires an IAR compiler to build, as well as custom drivers/software on the host device.  This bootloader is available in the 'an0042' branch, and has been removed from the master branch.  It is here for historical interest, and for compatibility with stock EFM32HG utilities.

## License

This project is broadly licensed under GPL-3.0, except for `toboot-api.h` which
is Apache-licensed. Several files carry their own (compatible) notices. See
[LICENSES.md](LICENSES.md) for the file-by-file list, what a distributor of source
and binaries has to do, and the open questions.
