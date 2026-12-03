<!--
SPDX-License-Identifier: GPL-3.0-or-later
Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
-->

# toboot-strict: design

What the bootloader does and why, in more detail than the
[README](README.md). The interface for applications is specified in
[API.md](API.md); how this is tested is in [TESTING.md](TESTING.md).

## Background

Upstream Toboot erases only the pages an application names in an "erase mask" in its header, and
lets a host skip even that in several ways: a download not starting with block 0 writes any page
without erasing anything; a header planted in application data replaces the mask; the order of
the erase can be exploited with a power cut; RAM of the previous application survives. Version 1
of this fork fixed those while keeping Toboot's conventions: headers on any page, the union of all
erase masks, header pages erased last, generation numbers deciding what boots. Those conventions
were where the complexity, and most of the findings, came from. Version 3.0 drops them. The analysis
of version 1 and upstream is kept in the git history (README of `v2.0-rc7+toboot-strict.1`) and in
[CHANGELOG.md](CHANGELOG.md).

## The rules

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

## Power cuts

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

## Updating the bootloader itself

The bootloader cannot rewrite itself. An updater ("booster", [updater/](updater/)) is installed
like any program; when it runs, it checks the bootloader image it carries (size, vectors, xxHash),
erases pages 0 to 7, writes the new bootloader, erases its own first page and resets into the new
bootloader. The updater of this fork is a page-16 program, so **the same file installs toboot-
strict on upstream Toboot, on toboot-strict.1 and on toboot-strict 3.0**. A power cut while it
rewrites pages 0 to 7 (well under a second) leaves a key that needs an SWD probe. A power cut
after that but before it erased its own first page leaves the new bootloader with the updater
still installed; the bootloader stays in DFU mode at power-on (the updater does not set the
autorun flag), and if the updater is started later it writes the same image again. Installing
an application replaces it.

## Images for toboot-strict on upstream Toboot

What upstream Toboot and toboot-strict.1 do with an image built for toboot-strict 3.0 (linked at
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
  makes them bootable. Toboot's old API (version 1.0) allowed using the space between 0x2000 and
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
