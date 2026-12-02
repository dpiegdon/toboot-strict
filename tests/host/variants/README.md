<!--
SPDX-License-Identifier: GPL-3.0-or-later
Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
-->

# Earlier versions of `toboot/dfu.c`, kept to show what the tests catch

`make test` builds the host tests three times. Against the current
`toboot/dfu.c` all tests must pass; against the two files here, tests must
fail. Both files are used unmodified. They are kept as files so that
`make test` works from a source tarball without git.

* `upstream/dfu.c`: upstream Toboot's `toboot/dfu.c` at commit `a0b00ae`
  (github.com/im-tomu/toboot, master after v2.0-rc7; identical to the
  v2.0-rc7 tag). SHA-256
  `b314152f64654a1aa799996963b6d1a25413d6fa75c10ad52ec0f72b767f46e8`.
  MIT license (Fadecandy DFU Bootloader, Copyright (c) 2013 Micah Elizabeth
  Scott), as stated in the file.
* `previous/dfu.c`: the first toboot-strict fix (block 0 first, consecutive
  blocks, range check of every block, installed header's page erased last),
  before the union erase. It applies only the erase mask of the header that
  boots, so a header planted in application data can switch the erase off.
  It carries the same MIT notice plus the fork's copyright line.
  `previous/compat.c` provides the `tb_config_page()` helper it needs.
