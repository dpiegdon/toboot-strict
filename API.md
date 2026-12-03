<!--
Rewritten 2026 for toboot-strict.2 by David Piegdon <dgit@piegdon.de>. The
upstream Toboot API V2.0 document it replaces is in the history of this
file; parts of the boot-token and watchdog sections are upstream's text.
Covered by the repository license, see LICENSES.md.
-->

# toboot-strict application interface (version 2)

This is the interface between toboot-strict `v2.0-rc7+toboot-strict.2` (and later, until this
document says otherwise) and the programs it installs and starts. It differs from upstream
Toboot's API V2.0 in where programs go, what is erased and what boots; the header structure,
the boot token and the USB interface are Toboot's.

Terms: *page* = 1024 bytes of flash; page n starts at address n × 0x400. The EFM32HG309 has 64
pages (64 KiB) and 8 KiB of RAM at 0x20000000.

## 1. Flash layout

| Pages | Addresses | Owner |
|---|---|---|
| 0 to 7 | 0x0000 to 0x1FFF | the bootloader (DFU never writes them) |
| 8 to 63 | 0x2000 to 0xFFFF | the application area: one program and its data |

There are two kinds of program:

* **Page-8 program**: starts at page 8 (linked at 0x2000), with a *toboot-strict header*. This is
  the kind for new applications (for example tomu-fido2). It may use pages 8 to 63.
* **Page-16 program**: starts at page 16 (linked at 0x4000), like an ordinary Toboot or AN0042
  application. It may use pages 16 to 63 and must leave page 8 alone (see 5.).

Only one program is installed at a time.

## 2. The header

A program's first page starts with its vector table (initial stack pointer at offset 0, reset
vector at offset 4). At offset 0x94, right after the EFM32HG's 37 vectors, is the header, a
`struct toboot_configuration` ([toboot/toboot-api.h](toboot/toboot-api.h)):

````c++
struct toboot_configuration {
    uint32_t magic;         // 0x57C7B002 (TOBOOT_STRICT_MAGIC) for a page-8 program
    uint16_t reserved_gen;  // ignored; stored as the image has it
    uint8_t  start;         // the program's first page: 8 (16 for a Toboot header)
    uint8_t  config;        // configuration flags, see below
    uint32_t lock_entry;    // 0x18349420 locks out entry with the pads, see below
    uint32_t erase_mask_lo; // ignored by toboot-strict
    uint32_t erase_mask_hi; // ignored by toboot-strict
    uint32_t reserved_hash; // filled in by the bootloader
} __attribute__((packed));
````

* **magic.** A page-8 program uses `TOBOOT_STRICT_MAGIC` = `0x57C7B002`. Toboot's V2 magic
  `0x907070B2` marks a page-16 program. The values differ on purpose: upstream Toboot and
  toboot-strict.1 do not recognise the toboot-strict magic, and toboot-strict refuses a Toboot
  header at page 8, so an image cannot be installed on a bootloader it was not built for by
  mistake.
* **start** must be 8 with the toboot-strict magic and 16 with Toboot's magic.
* **reserved_hash** is computed by the bootloader when it accepts block 0 (xxHash32 of the first
  20 bytes of the header, seed `0x037A5CF1`); leave it 0. A header whose hash does not match is
  not valid.
* **reserved_gen** is ignored. The bootloader neither sets nor reads it (it is covered by the
  hash). There is only ever one program, so there is nothing to choose between.
* **erase_mask_lo/hi** are ignored: every download erases pages 8 to 63 anyway. Tools and
  applications may keep filling them in (for example for upstream compatibility of the header
  format); they have no effect.
* **config**: `TOBOOT_CONFIG_FLAG_AUTORUN` (0x02): start the program at power-on; without it the
  bootloader runs after every power-on. `TOBOOT_CONFIG_FLAG_ENABLE_IRQ` (0x01): no effect
  (interrupts are enabled when the program starts, as in upstream). Other bits are reserved;
  leave them 0.
* **lock_entry** = `0x18349420` (`TOBOOT_LOCKOUT_MAGIC`): the bootloader is not entered when the
  pads are shorted at power-up. Use with care; the other entry conditions remain.

A page-16 program has a Toboot V2 header with start 16, a Toboot V1 header (word at 0x98 =
`0x00106FB0`: V1 magic, page 16; optionally `0x70B0` in the low half of the word at 0x94 to lock
out pad entry), or no header at all (legacy). V1 and legacy programs run with interrupts enabled
and without autorun, as on upstream Toboot.

## 3. Downloads (DFU)

USB IDs 1209:70b1, DFU 1.1, transfer size 1024 bytes, no upload (read-back). A download is a
sequence of DFU_DNLOAD requests with block numbers (wValue) 0, 1, 2, ..., each followed by
DFU_GETSTATUS until the device leaves dfuDNLOAD-SYNC/dfuDNBUSY, then a zero-length DFU_DNLOAD
and DFU_GETSTATUS: what `dfu-util -D` does.

1. **Block 0 decides the kind.** It must be at least 172 bytes (vectors and header), and be
   either a page-8 program (toboot-strict magic, start 8) or a page-16 program (Toboot V2 header
   with start 16, V1 header naming page 16, or no recognised header), with an initial stack
   pointer in RAM (0x20000008 to 0x20002000) and a reset vector in the program's own part of the
   flash (0x2000 to 0xFFFF for a page-8 program, 0x4000 to 0xFFFF for a page-16 program).
   Otherwise the request is refused: state dfuERROR, status **errFILE**, and nothing
   has been erased or written.
2. **Block N** belongs to page 8 + N (page-8 program, N up to 55) or 16 + N (page-16 program, N up
   to 47). Blocks must come in order, starting at 0; any other block number, or one past the end
   of the flash, is refused with **errADDRESS**. Blocks are 1024 bytes except possibly the last;
   a block whose length is not a multiple of 4 is padded with 0xFF.
3. **Invalidation and erase.** When block 0 is accepted, the bootloader erases pages 8 to 63,
   page 8 first, one page per DFU_GETSTATUS, and checks every page reads blank afterwards (else
   **errCHECK_ERASED**). It reports dfuDNBUSY (bwPollTimeout 1 ms) until all are erased. Each
   such GETSTATUS takes about one page erase time (about 20 ms) to answer, because the USB
   handler runs from flash and waits for the erase; the whole erase takes on the order of
   1.2 s, and the host only has to keep polling. Right before the erase of page 8 (in the same
   GETSTATUS), the bootloader programs 0 over the installed program's commit word (below): the
   marker at 0x2000 if it is there, else the magic at 0x2094; then over the other of the two
   words. Words that read 0 or 0xFFFFFFFF are left alone. The installed program is then
   unbootable before any of its bits is erased. If the commit word does not change at all (the
   write did not take), the download stops with **errPROG**, nothing is erased, and the
   installed program stays as it was and keeps working; such a key can no longer be updated
   through DFU (only through SWD). Once the commit word has changed, a failure on the other word
   does not stop the download: the program can no longer start anyway. This happens on every download, whatever was installed and
   whatever any header says.
4. **Programming.** Each block is written at the DFU_GETSTATUS after it, into erased flash, and
   read back (else **errVERIFY**). Words of value 0xFFFFFFFF are not programmed (the page is
   known blank there; programming them would only use up one of the two writes a flash word may
   get between erases), so an image may contain its storage pages as 0xFF. One word, the
   *commit word*, is not written with the blocks: for a page-8 program the header's `magic`
   field (0x2094), for a page-16 program the first word of page 8 (0x2000), which no block of it
   covers.
5. **Completion.** A zero-length DFU_DNLOAD in state dfuDNLOAD-IDLE (block 0 accepted, the erase
   done, every block written) completes the download: state dfuMANIFEST-SYNC. The next
   DFU_GETSTATUS writes the commit word (state dfuMANIFEST); the one after that moves to
   dfuMANIFEST-WAIT-RESET, and the watchdog resets the device. From dfuMANIFEST on, every request
   but DFU_GETSTATUS and DFU_GETSTATE is refused until the reset.
   * The commit word is `TOBOOT_STRICT_MAGIC` at 0x2094 (page-8 program; the header hash
     computed at block 0 covers it), or the *page-16 marker* `0x5167B016` at 0x2000 (page-16
     program).
   * A power cut while it is written can leave it erased or with some bits still 1; any such
     value is neither the magic nor the marker, so nothing is started.
   * A zero-length DFU_DNLOAD at any other moment is refused with **errNOTDONE** (or
     errSTALLEDPKT while the device is busy).
6. **Anything else ends the download**: an error, DFU_ABORT, DFU_CLRSTATUS, a USB reset that
   leads to a device reset, a power cut. If it ends before the first GETSTATUS after block 0,
   nothing has been written and the installed program is unchanged. Otherwise the installed
   program has been made unbootable (or its first page erased) and the new one has no commit
   word, so nothing is started; the next download starts with block 0 and erases everything
   again. DFU data is refused while the device is busy (errSTALLEDPKT).

## 4. Boot decision

At every reset the bootloader clears the RAM it does not use and then decides:

1. If the first word of page 8 is **not** the page-16 marker: page 8 must hold a page-8 program
   with a valid header (toboot-strict magic, start 8, correct hash) and sane vectors (as in 3.1).
2. If it **is** the marker: page 16 must hold a page-16 program (as in 3.1, reset vector at or
   above 0x4000; a Toboot V2 header must have start 16 and a correct hash).
3. If there is such a program, the bootloader still stays in DFU mode when: the boot token holds
   `0x74624346`; the program has failed to boot three times (boot_count, see 6.); the pads are
   shorted at power-up and the program does not set `lock_entry`; or it is a power-on and the
   program does not set `TOBOOT_CONFIG_FLAG_AUTORUN`. These are tested in this order: at
   power-on, a program without autorun gives reason 5 (8.) even with the pads shorted. Otherwise it starts the program: vector
   table relocated to its first page, interrupts enabled, stack pointer and reset vector from its
   vector table.
4. Otherwise it stays in DFU mode.

Because every download erases the whole area and writes the commit word last, at most one of the
two kinds can be present, and only after a complete download. A page-8 program whose bytes at
0x4000 happen to look like a page-16 program is still started at page 8 (rule 1 comes first), and
is never started at page 16 (there is no marker).

## 5. What an application must and must not do

* **Must** start with a vector table and carry a valid header at offset 0x94 of its first page
  (page-8 program), or be an ordinary Toboot/AN0042 program linked at 0x4000 (page-16 program).
* **Must** feed or disable the watchdog right away (see 7.) and set `boot_count` (6.) to 0 once
  it has started properly: the bootloader increments it at every start of the program, and if a
  start finds it at 3 or more it stays in DFU mode. A program that never clears it is started at
  most three times after each bootloader session.
* **Must not** expect any of its flash data to survive a firmware update: every download erases
  pages 8 to 63. Back up what must survive through the application's own interface first.
  Storage pages need not be part of the image; if they are, as 0xFF, they cost download time but
  no flash writes.
* **Must not** write to or erase pages 0 to 7. (It could; no bootloader can prevent a running
  program from rewriting flash. Doing so breaks the key. The updater in [booster/](booster/) is
  the one program meant to do it.)
* A page-16 program **must not** erase page 8 or write its first word: the marker there is what
  makes it bootable.
* A page-8 program **must** have its reset entry (the reset vector, word 1 of its vector table)
  below 0x4000. Reason: upstream Toboot and toboot-strict.1 do not know the toboot-strict magic,
  so if such an image is downloaded to them by mistake they load it at 0x4000 as a legacy
  program and then jump to its reset vector. Below 0x4000 that lands outside the misplaced image
  (in erased flash or an old program's remains: it faults, and after three failed boots they
  stay in the bootloader); at or above 0x4000 it would execute some unrelated part of the
  image. toboot-strict does not check this; the application's link should. For the same reason
  every other vector (entries 2 to 36: NMI, HardFault, the interrupts) **should** be 0 or point
  below 0x4000: a fault taken there with the vector table relocated to 0x4000 uses them.
* **Should** lock the debug interface (SWD) if it keeps secrets; otherwise flash can be read
  without going through the bootloader.
* **Should** wipe secrets from RAM before it resets into the bootloader. The bootloader clears
  the RAM it does not use at every reset, but not the boot token and the few words of stack in
  use at that moment.
* Data the application stores at run time can be anything: the bootloader looks at nothing but
  the first word of page 8, the vectors and header of page 8, and (with the marker) the vectors
  and header of page 16.

## 6. Boot token

The first 8 bytes of RAM (0x20000000 to 0x20000007) are reserved for the boot token:

````c++
struct toboot_runtime {
    uint32_t magic;       // set to 0x74624346 and reset to enter the bootloader
    uint8_t  boot_count;  // incremented by the bootloader at each start; set it to 0
    uint8_t  board_model; // 0x23 for Tomu
    uint16_t reserved;
};
````

Setting `magic` to `0x74624346` and resetting enters the bootloader even with `lock_entry` set.
If `boot_count` reaches 3 (the program did not clear it three starts in a row), the bootloader
stays in DFU mode.

## 7. Watchdog

The bootloader leaves the watchdog running. The program must disable it or start feeding it
right away. A quick hack to disable it:

````c++
*(uint32_t *)0x40088000UL = 0;
````

## 8. USB product string

`toboot-strict (N) <version>`, for example `toboot-strict (4) v2.0-rc7+toboot-strict.2`. N is the
reason the bootloader runs: 1 boot token, 2 three failed boots, 3 no program, 4 pads shorted,
5 power-on without autorun. They are tested in the order 5, 1, 4, 2, 3, and the first that
applies is shown: at power-on, a key without a program, or with a program without autorun,
shows 5, even with the pads shorted; 3 appears only after a reset that is not a power-on and
has none of the other reasons, for example a watchdog or lock-up reset while no program is
installed.
