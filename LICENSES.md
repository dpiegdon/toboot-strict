<!--
SPDX-License-Identifier: GPL-3.0-or-later
Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
-->

# Licenses

This is a summary for people who distribute toboot-strict, written from the
notices in the files themselves. It is not legal advice; the "open questions"
section lists what could not be settled from the files alone.

## Short answer

* **The bootloader as a whole (source and the built images) must be
  distributed under the GNU GPL, version 3** ([LICENSE](LICENSE)).
* What forces it: `src/usb_dev.c` is GPL-3.0-or-later (from Chopstx), and
  the Toboot files that carry no notice of their own (`main.c`, `toboot.c`,
  `updater.c`, ...) are under the repository license, which upstream's
  README gives as "GPL-3.0". All the other components (MIT, ISC, BSD-2-Clause,
  Apache-2.0) are compatible with GPLv3 and can go into a GPLv3 work, but
  not the other way round.
* **"Version 3 only" or "version 3 or later"?** Upstream names version 3 and
  does not add "or later", so the safe reading for the upstream Toboot files
  is GPL-3.0-only. That makes the combination GPL-3.0-only. The owner cannot
  relabel the whole work "or later" without the upstream authors' agreement.
* **New files in this fork** are marked GPL-3.0-or-later (see below). Those
  are the owner's own work, so the owner may choose a different license for
  them alone (for example a permissive one, so others can reuse the host test
  harness), as long as it is GPLv3-compatible. Choosing "or later" does not
  change what the combined work must be distributed under.

Three points are **not** settled: the extra condition in the PJRC notices,
the ARM CMSIS EULA notice in the Silicon Labs linker script used for the
updater, and the origin of `src/mcu.h`. See "Open questions".

**What this means for a public release.** Publishing the source of this fork
(on GitHub, as a tarball) is what upstream has done for years with the same
files and notices. It keeps all notices intact and adds nothing new to the
open questions, so it is reasonable to do. Binary release assets are
Corresponding-Source-complete when the tag is published with them.
The two notices in question are upstream's, not the fork's, and they also apply
to the bootloader images upstream itself publishes. The cautious path is to
publish the source and the binaries, and to ask upstream (im-tomu/toboot, Sean
Cross) three things: whether the PJRC-derived USB files may be treated as plain
MIT, or should be replaced; whether `updater/tomu.ld` may be replaced by a
zlib-licensed linker script from a later Silicon Labs SDK, or by a newly
written one; and where `src/mcu.h` came from. Selling or giving away keys
with the bootloader installed adds the User Product duties described below.
Settle the questions first if that is planned.

## What a distributor has to do

**Source** (a fork on GitHub, a tarball):

* Keep every existing copyright and license notice unchanged (required by
  MIT, ISC, BSD-2-Clause, Apache-2.0 and GPLv3).
* Ship [LICENSE](LICENSE) (GPLv3) and [LICENSES/Apache-2.0.txt](LICENSES/Apache-2.0.txt)
  (required by Apache-2.0 for `src/toboot-api.h`).
* Mark modified files as modified, with a date (GPLv3 section 5a). The
  source files changed by this fork say so in their headers; the git history
  and [CHANGELOG.md](CHANGELOG.md) describe the changes.

**Binaries** (`release/*.bin`, `*.dfu`, `*.elf`, `*.ihex`, and **keys sold or
given away with the bootloader installed**):

* GPLv3 section 6: provide the Corresponding Source of exactly what was
  built: this repository at the commit it was built from, including the
  Makefiles, `version.mk` and the linker scripts. Either ship the source with
  the binary, or give a written offer valid for three years, or (for
  downloads) point to a server that hosts the source next to the binary. A
  git tag for each release plus a link in the release notes is the simplest
  way.
* Include the license texts and notices with the binaries (GPLv3; BSD-2-Clause
  clause 2 for xxHash; MIT/ISC notices). `make release` copies LICENSE,
  LICENSES.md and LICENSES/ into `release/` for this reason.
* **Keys with the bootloader installed are "User Products"** in the sense of
  GPLv3 section 6. If you distribute such keys, you must also provide the
  "Installation Information" needed to install a modified bootloader, as long
  as anybody (including you) still can. For Toboot that is the booster
  procedure in the README (no keys or signatures are involved). If the keys
  are shipped with the debug interface locked, the booster path is the way
  to install a modified version, and it must remain documented.
* The firmware that runs *on top of* Toboot (for example a FIDO application)
  is a separate program loaded by the bootloader, not a derivative of it. It
  has its own license. Only `src/toboot-api.h` (Apache-2.0) is meant to be
  compiled into applications.

## File by file

Copyright holders as given in the files. "none" means the file has no notice
of its own; such files are covered by the repository license (GPLv3, see
above). Images and videos carry no notice.

| File(s) | License | Copyright holders (from the file) |
|---|---|---|
| `src/dfu.c`, `src/dfu.h` | MIT (Fadecandy) | 2013 Micah Elizabeth Scott; dfu.c also 2026 David Piegdon (changes in this fork) |
| `src/usb_dev.c` (modified in this fork) | GPL-3.0-or-later, plus an additional permission (GPLv3 s.7) to ship non-source forms with a written offer instead of the GPL text | 2017 Sergei Glushchenko; portions 2013 PJRC.COM, LLC |
| `src/usb_desc.c`, `src/usb_desc.h`, `src/usb_dev.h` | MIT with PJRC's extra condition 2 (see open questions) | 2013 PJRC.COM, LLC |
| `src/webusb_defs.h` | ISC | 2016 Devan Lai |
| `src/xxhash.c`, `src/xxhash.h`, `updater/xxhash.c`, `updater/xxhash.h` | BSD-2-Clause | 2012-2016 Yann Collet |
| `src/toboot-api.h` | Apache-2.0 (modification noted in the file, as Apache-2.0 section 4 requires) | 2019 Sean Cross |
| `src/main.c`, `src/toboot.c`, `src/updater.c`, `src/vectors.c`, `src/reset_handler.c`, `src/board.h`, `src/toboot-internal.h`, `src/toboot-bl.ld`, `src/Makefile` | none (repository license, GPLv3) | not stated; upstream Toboot authors (Sean Cross and contributors, see git history) |
| `src/mcu.h` | none (see open questions) | not stated; contents follow the Silicon Labs EFM32HG device headers |
| `updater/main.c`, `updater/booster.h`, `updater/make-booster.c`, `updater/Makefile` | none (repository license, GPLv3) | not stated; upstream Toboot authors |
| `updater/tomu.ld` | "subject to ARM's CMSIS END USER LICENSE AGREEMENT" (see open questions) | 2016 Silicon Laboratories, Inc. |
| `openocd/build-openocd.sh` | GPL-3.0-or-later | 2017 Aleksa Sarai |
| `openocd/*.cfg`, `openocd/*.conf`, `openocd/README.md`, `updater/README.md`, `API.md`, `README.md` | none (repository license) | not stated |
| `media/*`, `openocd/*.png`, `openocd/*.jpg` | none | not stated |
| `tests/host/variants/upstream/dfu.c` | MIT (Fadecandy); unmodified copy of upstream's `toboot/dfu.c` at `a0b00ae`, kept as a test fixture | 2013 Micah Elizabeth Scott |
| `tests/host/variants/v1/dfu.c` | MIT (Fadecandy); toboot-strict.1's `dfu.c`, kept as a test fixture | 2013 Micah Elizabeth Scott; 2026 David Piegdon |
| `tests/host/variants/v1/toboot.c`, `tests/host/variants/v1/toboot-internal.h` | none (repository license, GPLv3); toboot-strict.1's files, kept as test fixtures | upstream Toboot authors; changes 2026 David Piegdon |
| `LICENSE` | GPLv3 text | Free Software Foundation |
| `LICENSES/Apache-2.0.txt` | Apache-2.0 text (added by this fork) | Apache Software Foundation |
| **New in this fork:** `Makefile`, `version.mk`, `tests/host/**` (except the files in `variants/` listed above), `tests/hw/check_dfu_erase.py`, `tools/verify_release.py`, `LICENSES.md`, `CHANGELOG.md`, `DESIGN.md`, `TESTING.md` | GPL-3.0-or-later | 2026 David Piegdon |

Files changed by this fork, keeping their existing notices: `src/dfu.c`,
`src/toboot.c`, `src/toboot-internal.h`, `src/reset_handler.c`,
`src/main.c`, `src/updater.c`, `src/board.h`, `src/toboot-api.h`,
`src/toboot-bl.ld`, `src/usb_dev.c`, `src/Makefile`,
`updater/main.c`, `updater/booster.h`, `updater/make-booster.c`,
`updater/README.md`, `.gitignore`.  `README.md` was rewritten.
`API.md` was rewritten for toboot-strict 3.0 and keeps some of upstream's text;
like upstream's, it carries no license notice of its own (repository
license).

Removed by this fork: `bin/dfu-util.exe` and `bin/dfu-suffix.exe` (Windows
builds of dfu-util, GPL-2.0-or-later, shipped without their source), and
upstream's v2.0-rc7 images in `prebuilt/` (affected by the vulnerabilities
described in DESIGN.md); also upstream's `tests/secure-erase/`, `tomu.ld`
at the top level, `blackmagicprobe/`, `API-1.0.md` and the videos in
`media/`, which this fork does not use.  The source directories were
renamed: upstream's `toboot/` is `src/`, its `booster/` is `updater/`.

## Open questions

1. **PJRC condition 2** (`usb_desc.c`, `usb_desc.h`, `usb_dev.h`; parts of
   `usb_dev.c`): "If the Software is incorporated
   into a build system that allows selection among a list of target devices,
   then similar target devices manufactured by PJRC.COM must be included in
   the list of target devices and selectable in the same manner." This is a
   requirement beyond the MIT license. Toboot's Makefile has a `BOARD=`
   selection (TOMU, BAM_03). GPLv3 does not allow further restrictions
   (sections 7 and 10), so whether these files can be part of a GPLv3 work
   is unclear. It is a long-standing upstream situation. Options: ask
   PJRC/upstream for a clarification, or replace the few PJRC-derived parts
   (descriptor tables and declarations) with independently written code.
2. **Silicon Labs linker scripts** carry a pointer to the ARM CMSIS EULA,
   which is not an open-source license. `updater/tomu.ld` is used to build
   the boosted updater, so it is part of that binary's Corresponding Source.
   Toboot itself is linked with `src/toboot-bl.ld`, which has no such
   notice. Later Silicon Labs SDK releases distribute the equivalent files
   under the zlib license. Replacing `updater/tomu.ld` with a
   zlib-licensed or newly written script would settle this, but it changes
   the booster build, so it has been left as is.
3. **`src/mcu.h`** has no notice, but its register definitions and
   comments follow the Silicon Labs EFM32HG CMSIS device headers. Those
   were published under a permissive zlib-style license that asks for the
   notice to be kept. Provenance could not be confirmed from this clone.
4. **Media files** (photos, animations, videos) and the Black Magic Probe /
   OpenOCD images have no license statement.
5. The **"GPL-3.0" without "or later"** reading above. Upstream's intent may
   have been "or later". That only matters for a future GPL version.
