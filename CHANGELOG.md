<!--
SPDX-License-Identifier: GPL-3.0-or-later
Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
-->

# Changelog

All notable changes of toboot-strict, the fork of Toboot started from upstream commit `a0b00ae`.

## v2.0-rc7+toboot-strict.1 (unreleased)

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
