<!--
SPDX-License-Identifier: GPL-3.0-or-later
Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
-->

# Changelog

All notable changes of toboot-strict, the fork of Toboot started from upstream commit `a0b00ae`.

## v3.0

USB: the manufacturer string is `toboot-strict` (was `Kosagi`), bcdDevice
is the version (3.00), and the WebUSB landing page (`dfu.tomu.im`) is no
longer announced; without it the device is a plain USB 2.0 device with no
BOS descriptor.

Not compatible with Toboot's conventions any more; see "How it
differs from Toboot" in the README.

### Changed (interface; specified in API.md)

- Fixed layout: pages 0-7 are the bootloader's, pages 8-63 the application
  area. A program starts at page 8 (new toboot-strict header magic
  `0x57C7B002`, start 8) or at page 16 (Toboot V2 header with start 16, V1
  header naming page 16, or no header). Programs anywhere else are refused
  (errFILE). Block 0 must also have a stack pointer in RAM and a reset vector
  in the application area.
- Every download erases pages 8-63 (page 8 first, one page per
  DFU_GETSTATUS, each checked blank) before anything is written, whatever is
  installed. Before the erase of page 8, 0 is programmed over the installed
  program's commit word (the marker at 0x2000 if present, else the magic at
  0x2094), then over the other of the two words; words reading 0 or
  0xFFFFFFFF are skipped. So an interrupted erase, which leaves most bits as
  they were, cannot start the old program with a damaged first page. If the
  commit word does not take the write (or the flash controller stays busy),
  the download stops with errPROG before anything is erased and the old
  program keeps working. Erase masks and generation numbers are ignored; the bootloader
  no longer scans flash for headers or chooses among several programs, and no
  longer writes the generation field.
- One "commit word" is written last, when the download is complete
  (zero-length DNLOAD in dfuDNLOAD-IDLE, then GETSTATUS): the header magic of
  a page-8 program (0x2094), or the marker `0x5167B016` at 0x2000 for a
  page-16 program. Nothing is started without it, and a partly written commit
  word is neither value, so an interrupted download is never bootable.
- Boot decision: the page-8 program, or with the marker the page-16 program,
  else stay in the bootloader.
- After the zero-length DNLOAD has been processed, every request but
  GETSTATUS/GETSTATE is refused until the reset. A zero-length DNLOAD outside
  a download is refused (errNOTDONE). Errors: errFILE (block 0),
  errCHECK_ERASED, errVERIFY (blocks are read back after programming).
- USB product string `toboot-strict (N) <version>` (was `Tomu Bootloader (N)
  <version>`); USB IDs unchanged.
- The link fails if the bootloader does not fit into pages 0-7 or leaves
  less than 512 bytes of RAM for its stack.
- Flash is programmed synchronously from DFU_GETSTATUS; the flash interrupt
  handler is gone. An abort during an erase no longer leaves the bootloader
  unable to accept a new download.
- USB: the data offset of DFU_DNLOAD is reset for every request. Before, a
  DNLOAD that followed another one without a control read in between was
  taken as complete at once, with the previous block's data.
- Booster: before it erases anything it now enables the low-energy interface
  clock, turns the watchdog off and waits for several watchdog periods, so
  that a watchdog that is still running resets the key before anything is
  written rather than in the middle. (It does not wait for WDOG_SYNCBUSY
  after clearing EN: on hardware that flag never cleared, and a first
  version that waited for it refused to install.)
- `make release` writes SHA256SUMS and the license files only after all
  tests and checks have passed. `verify_release.py` also checks that the
  booster has no .data section (its final code is inlined) and that the code
  run while the flash is busy lies in RAM.
- Booster (updater): one build, as before linked at 0x4000 with a Toboot V2
  header, so the same file installs toboot-strict on upstream Toboot,
  toboot-strict.1 and toboot-strict 3.0. It now erases all eight bootloader
  pages, writes only the payload (it used to copy whole pages, including
  flash after the payload), and refuses a payload under 1 KiB, over 8 KiB, or
  with an implausible stack pointer or reset vector. `make-booster` makes the
  same checks and takes an optional booster image argument.
- Words of value 0xFFFFFFFF are never programmed (they are verified blank
  instead), so storage pages in an image cost no flash writes.
- A page-16 program's reset vector must lie at or above 0x4000 (at block 0
  and at boot).
- Waiting for a word write is bounded and no longer writes the watchdog
  (whose command register must not be written again before it has
  synchronised); a flash controller that stays busy ends the download with an
  error.
- The RAM copy of the vector table is aligned to 256 bytes (what the
  Cortex-M0+ needs for this table) instead of 1024; this gives the stack
  about 1.5 KiB more.
- Size: 5312 bytes (toboot-strict.1: 5988 bytes).

### Added

- `TOBOOT_STRICT_MAGIC` in `toboot-api.h`.
- Host tests rewritten for the new rules (oracle I1-I6, power cuts at every
  flash operation and request with six models of a cut erase or write, among
  them independent bit flips that leave a header intact), run also
  against upstream and toboot-strict.1 (`tests/host/variants/v1/`, replacing
  the first-fix variant). The release updater and, if present next to the
  repository, upstream's prebuilt updater are downloaded in the tests.
- `tests/hw/check_dfu_erase.py` tells upstream, toboot-strict.1 and .2 apart and
  probes the block-0 rules of .2 without writing; optional `--erase-test`.

- `DESIGN.md` and `TESTING.md`; the README was rewritten.

### Changed (layout)

- The sources moved: `toboot/` is now `src/`, `booster/` is `updater/`,
  `tests/check_dfu_erase.py` is `tests/hw/check_dfu_erase.py`,
  `tests/verify_release.py` is `tools/verify_release.py`.  Older entries
  below use the old names.

### Removed

- Upstream's `tests/secure-erase/` (a test of erase masks, which are
  ignored now), `blackmagicprobe/`, `API-1.0.md`, the top-level `tomu.ld`,
  the videos in `media/`, and the placeholder READMEs in `bin/` and
  `prebuilt/`.
- Programs at pages other than 8 and 16, header scanning, the union-of-masks
  erase and its ordering, boot selection by generation, the fake header for
  V1/legacy programs (they get the same defaults directly).

## v2.0-rc7+toboot-strict.1

### Security

- Before a download writes anything, the union of the erase masks of every
  valid header in flash is erased, not only the mask of the header that boots.
  Before, data an application stored at offset 0x94 of a page (for example a
  user name) could form a valid header with generation 0xffff and an empty
  mask, and the next download erased nothing.
- Pages holding headers are erased after all other pages. A header page is
  erased only after the header pages it names (the highest first when headers
  name each other in a cycle). A power cut therefore never leaves data that a
  header on a lower page names without an intact header naming it (residual
  cases for other pages are in the README). This replaces "installed header's page last", which a planted header
  with a higher generation could defeat.
- A header is only chosen as the installed program if it lies at the start
  page it declares and not in a page that a header on a lower page names for
  erasure. Before, any data that validated as a header and carried the highest
  generation number decided which code was started at the next boot, and
  pushed the generation of the next real installation to 0.
- At reset, Toboot clears all RAM it does not use, from the end of its code up
  to the stack pointer. Before, about 1 KiB of the previous application's RAM
  survived into the next application after a non-power-on bootloader entry.
- DFU downloads must start with block 0 and continue with consecutive block
  numbers. Before, a download starting with any other block number wrote that
  flash page without applying the installed application's erase mask and
  without checking it against Toboot's own pages. After an error, DFU_ABORT,
  DFU_CLRSTATUS or a completed download, the next download must start again at
  block 0 and repeats the erase.
- Every block is checked to lie between the end of Toboot and the end of
  flash, not only block 0.
- Before, an erase driven slowly by the host and then interrupted could remove
  the installed application's header (and with it the erase mask) while other
  secret pages were still intact. The ordering described above prevents that.
- DFU_DNLOAD data is rejected while a block is still being erased or
  programmed; it used to overwrite the buffer being programmed.
- A block of 1 to 3 bytes no longer makes the programming loop run past the
  block.

### Changed

- Removed `bin/*.exe` (third-party dfu-util Windows builds without source) and
  upstream's vulnerable v2.0-rc7 images in `prebuilt/`.
- `make release` builds reproducible ELF files (`-ffile-prefix-map`).
- `tests/check_dfu_erase.py`: default probe page 51 (unused in the security
  key firmware's layout), reports whether the product string says
  toboot-strict, and has an optional `--unmapped` probe that writes nothing.

- A final block whose length is not a multiple of 4 is now written completely,
  padded with 0xFF. Before, its last 1 to 3 bytes were dropped.
- A rejected block 0 no longer leaves the flash state machine stuck until reset.
- Version string comes from `version.mk` (`v2.0-rc7+toboot-strict.1`) instead
  of `git describe`. USB product string: `Tomu Bootloader (N) v2.0-rc7+toboot-strict.1`.
- Mask bit arithmetic uses unsigned shifts (`1 << 31` was undefined behaviour in
  C). The "never erase Toboot" step is a single 64-bit mask operation; the old
  loop cleared the wrong bit for pages 32 and up (unreachable with the current
  Toboot size).
- `API.md`: field order of `struct toboot_configuration` corrected to match
  `toboot-api.h`; erase guarantees, the rule never to store host-controlled data
  at offset 0x94 to 0xAB of a flash page, and recommendations for applications
  added.

### Added

- Host-side unit tests with a simulated flash controller (`make test`), checked
  against upstream's `dfu.c` and the first version of this fix, both kept in
  `tests/host/variants/`; no git needed.
- `make release` with structural verification of the boosted updater
  (`tests/verify_release.py`).
- `tests/check_dfu_erase.py` to check a device for the block-0 bypass.
- `LICENSES.md`, `LICENSES/Apache-2.0.txt`.
