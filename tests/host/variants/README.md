<!--
SPDX-License-Identifier: GPL-3.0-or-later
Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
-->

# Earlier versions of the download code, kept to show what the tests catch

`make test` builds the host tests three times. Against the current
`toboot/dfu.c` and `toboot/toboot.c` all tests must pass; against the files
here, tests must fail. The files are used unmodified and kept as files so
that `make test` works from a source tarball without git.

* `upstream/dfu.c`: upstream Toboot's `toboot/dfu.c` at commit `a0b00ae`
  (github.com/im-tomu/toboot, master after v2.0-rc7; identical to the
  v2.0-rc7 tag). SHA-256
  `b314152f64654a1aa799996963b6d1a25413d6fa75c10ad52ec0f72b767f46e8`.
  MIT license (Fadecandy DFU Bootloader, Copyright (c) 2013 Micah Elizabeth
  Scott), as stated in the file. It is built with `v1/toboot.c` and
  `v1/toboot-internal.h`, which have the same interface as upstream's plus
  the flash-address hook the tests need (upstream's `toboot.c` reads flash
  at absolute addresses); `v1/toboot.c` differs from upstream's only in
  which header it selects to boot.
* `v1/`: `toboot/dfu.c`, `toboot/toboot.c` and `toboot/toboot-internal.h`
  of toboot-strict.1 (`v2.0-rc7+toboot-strict.1`, commit `0ed0930`):
  union of the erase masks of all headers, header pages erased last, block
  0 first and consecutive blocks. `dfu.c` carries the MIT notice plus the
  fork's copyright line; `toboot.c` carries the fork's modification note,
  `toboot-internal.h` no notice at all (as in that version).

Because those versions only install Toboot images, the tests use images
with Toboot's V2 magic and start page 8 there (`APP_MAGIC` in the Makefile)
and the oracle's boot rule for them is "page 8 holds a valid Toboot V2
header with start 8 and sane vectors".

What fails, and why (`make test` prints the invariants each test breaks;
see `../sim.c` for I1..I6):

* **I1 (old data present when programming starts)**, on both: neither erases
  the whole application area. They erase the pages named by erase masks and
  the pages they write; everything else of the previous program survives
  next to the new one.
* **I3 (something bootable that is not a complete download)**, on both:
  block 0 (vector table and header) is programmed first, so a download
  interrupted after block 0 leaves a bootable page 8 with the rest missing.
  Also, while they erase the mask pages, the installed program's header is
  still intact (toboot-strict.1 erases header pages last on purpose), so a
  power cut leaves the old program bootable with part of its storage erased.
* **I2 (bootloader pages written)**, on both: for them pages 6 and 7 are
  application pages (they end at page 6); for toboot-strict.2 those belong
  to the bootloader. Upstream also writes any page a host names as the first
  block ("a download starting with a block other than 0").
* **I4/I6 (writes)**, on both: they program 0xFFFFFFFF words and rewrite
  words without erasing them; and they have no invalidation step, so the
  tests of a power cut early in the erase of page 8 (bit-level model) find
  the old program bootable with a damaged first page.
* Functional checks fail on both because they implement other rules: page-16
  programs without the commit word at 0x2000, no errFILE refusals, a
  zero-length DNLOAD without a download starts the manifest phase.

What passes: only "a download starting with a block other than 0 is
refused", on toboot-strict.1, which introduced that rule.
