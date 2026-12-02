# toboot-strict: Toboot with a strict secure-erase download path

toboot-strict is a DFU bootloader for the [EFM32HG Tomu board](https://github.com/im-tomu/tomu-hardware)
(and the other boards Toboot supports). It supports easy, driver-free firmware updates.

**Origin.** toboot-strict is a fork of [Toboot](https://github.com/im-tomu/toboot) by Sean Cross
and contributors, taken at commit `a0b00ae` (master after the v2.0-rc7 release). It differs from
upstream in how firmware downloads are accepted and in what is erased before one is written.
Upstream lets a host skip the erase of the pages an application has declared secret (see
[Security](#security-the-erase-mask-bypass)). It also clears leftover RAM at reset. The
USB IDs (1209:70b1), the DFU interface, the application API ([API.md](API.md)) and the flash
layout are unchanged. Existing applications and tools keep working. Everything else in this README
up to "Using Toboot" is specific to this fork; the rest is upstream's documentation with small
corrections.

## Security: the erase-mask bypass

### Threat model

A security key (for example a FIDO or OpenPGP application) keeps secrets in flash and declares
those pages in the `erase_mask_lo`/`erase_mask_hi` fields of its Toboot V2 header. The bootloader
promises to erase these pages before it writes any new firmware. The attacker has physical access
to the key and can enter the bootloader (short the pads at power-up, or use any other entry
condition listed under [Entering Toboot](#entering-toboot)). They can send arbitrary USB control
requests and remove power at any moment. Through the application's normal interface (before
entering the bootloader) they can also make it store data of their choice, such as a user name.
Their goal is to read the secrets, or to change them (for example reset a PIN retry counter),
without the erase.

Out of scope: reading flash through SWD (the application must lock the debug interface; Toboot
does not), fault injection and invasive attacks.

### The vulnerabilities

1. **Download not starting with block 0** (`toboot/dfu.c`). Upstream applies the erase mask, the
   "do not overwrite Toboot" check and the header processing only when a DFU_DNLOAD has block
   number (wValue) 0. A first DNLOAD with wValue = N writes flash page N directly (address
   N * 1024): no erase, no address check. That allows:
   * overwriting a single storage page (for example clearing a PIN retry counter);
   * planting a small program with a valid V2 header and a higher generation number on a free
     page; it boots next with the secrets still in place and can read them out;
   * overwriting Toboot itself (pages below the first free page).

   Later blocks were never checked against Toboot or the end of flash. Block numbers could skip,
   repeat or go backwards, and an aborted or failed download could be continued without block 0.
2. **A header planted in application data replaces the erase mask** (`toboot/toboot.c`,
   `toboot/dfu.c`). Toboot treats any flash page with the V2 magic at offset 0x94 and a matching
   hash as an application header, and applies only the mask of the one with the highest
   generation. The hash is an unkeyed xxHash with a public seed, so anyone can compute it. If an
   application stores host-supplied bytes at offset 0x94 of a page (for example the security key
   firmware's first resident credential: its user id and name land on page 56 at that offset), a
   user can make it store a "header" with generation 0xffff and an empty mask. The next download
   then erases nothing, and a new application can read every secret.
3. **Erase order** (`toboot/dfu.c`). The host drives the secure erase one page per DFU_GETSTATUS
   request, in ascending page order. If the installed application's own header page is part of
   the erase set, it is erased early: always with an "erase everything" mask, which API.md
   suggests, and always when a V1 or legacy image is downloaded, because those erase every V2
   header. An attacker who stops polling at that moment and pulls power leaves a device whose
   remaining secret pages are intact but which no longer has a header asking for them to be
   erased. The next download then skips the erase.
4. **RAM left over for the next program** (`toboot/reset_handler.c`). Toboot initialised only
   the RAM it uses. After a bootloader entry that is not a power-on (boot token, three failed
   boots, a reset with the pads shorted) and a download, the new application could read what the
   previous one left in about 1 KiB of RAM: the gap after Toboot's code and the space below its
   stack. For the security key firmware that includes the PIN hash, PIN token and key agreement
   key.
5. Smaller issues found on the way: a block of 1 to 3 bytes made the programming loop underflow
   and write far past the block. Data for the next block could overwrite the buffer that a block
   in flight was still being programmed from. A rejected block 0 left the flash state machine
   stuck until reset.

**Affected versions.** Items 1 to 5 are present in upstream at v2.0-rc7 and at `a0b00ae` (the
relevant files are identical in both), and in upstream's v2.0-rc7 binaries. The history available
to this fork starts in June 2018 (shallow clone); `dfu.c` has not changed since then. Earlier
releases such as v2.0-rc4 could not be inspected. They use the same Toboot V2 header scheme and
are probably affected, but that is an assumption.

### The fix

In toboot-strict, whatever sequence of USB requests arrives:

* A download must start with block 0 and continue with consecutive block numbers. Anything else
  is rejected (DFU state dfuERROR, status errADDRESS) without touching flash. Completion, an
  error, DFU_ABORT and DFU_CLRSTATUS end a download; the next one starts again at block 0 and
  runs the erase again.
* Block 0 erases the **union of the erase masks of every valid header** in flash (pages 6 to 63),
  not only of the header that boots. A planted header can add pages to the erase, never remove
  any, and its generation number has no influence on what is erased. Nothing is programmed until
  the whole union has been erased.
* Pages that hold a header are erased after all other pages. Among them, a page is erased only
  once it names no other header page still waiting; if none qualifies, the highest goes first.
* Every block, not only block 0, must lie at or above the end of Toboot
  (`tb_first_free_address()`) and inside the flash.
* DFU_DNLOAD data is not accepted while a block is still being erased or programmed.
* A final block whose length is not a multiple of 4 is padded with 0xFF and written completely.
  Upstream silently dropped the last 1 to 3 bytes, and for a 1 to 3 byte block programmed far
  past the end.
* At every reset, before anything else runs, Toboot clears all RAM it does not use, from the end
  of its code up to the stack pointer. Only the 8-byte boot token at 0x20000000 and the few words
  of stack in use at that moment are kept.

**What holds at a power cut.** Call a page *protected* if it holds data and some valid header
names it, and *anchored* if such a header lies on a lower page (or, outside the erase of that
very page, on the same page: see R2). At any point where
power can be cut, including in the middle of an erase:

* nothing has been programmed while a protected page still held data;
* every anchored protected page is still named by an intact header, so the next download erases
  it again.

That covers the normal layout: an application's header is at its start page, below its code and
storage, so all of its mask above that page is anchored. Planted headers sit in storage, above the
application's header, so they cannot take that guarantee away. The tests check this property
directly (see below). Two residual cases remain:

* **R2:** a page holding a header that names itself, named by no other header, can be left partly
  erased if power is cut during its own erase. The next download does not erase it again. With an
  "erase everything" mask, this is the application's first page (vector table and code). Keep
  secrets out of the page that holds your header.
* **R3:** a page named *only* by headers above it is not guaranteed. With storage above the
  application's header, as API.md asks for, that is only ever a page an attacker "protected" with
  a planted header, such as the application's own first page named by a header planted in
  storage. An application that keeps secrets *below* its header loses the guarantee for them if
  a header can be planted there.

Toboot's own pages can still only be replaced the intended way: by downloading the
[booster](booster/) updater as an ordinary application, which goes through the erase above. It
then rewrites Toboot from its own code when it runs. Note that *any* application can rewrite
flash, Toboot included. The protection is that no new application can be installed before the
secrets are erased.

### Rule for application authors

**Never store host-controlled data in the 24 bytes at offset 0x94 to 0xAB of any flash page**
(the place of a Toboot V2 header). A valid header there is taken as a header. Upstream Toboot then
lets it switch the secure erase off (vulnerability 2). toboot-strict tolerates it only in the
sense that the erase can never shrink, and that it is not booted while it lies in storage named
by the application's own header. Such a header can still add pages to the erase. Keep everything
an application writes at run time inside its erase mask: a planted header in a page that no
header names, with a start field equal to its own page, is indistinguishable from a second
program. See [API.md](API.md)
for the other recommendations (V2 header, every secret page in the mask, debug lock, no secrets
in the header page).

### Known limitations

* The erase mask only protects applications with a V2 header. V1 and legacy applications get a
  mask of zero.
* Toboot can still be entered by the boot token magic in RAM (works even with `lock_entry`), after
  three failed boots (`boot_count` at 0x20000004 is incremented by Toboot and must be cleared by
  the application), when no valid application is present, and at every power-on unless the
  application sets `TOBOOT_CONFIG_FLAG_AUTORUN`. This is harmless for the secrets now, because the
  only thing the bootloader allows is a download, and that erases them first. There is no DFU
  upload (read-back) at all.
* The generation counter is 16 bits and wraps after 65535 updates. An image with generation 0 is
  never selected to boot, so after a wrap an older image keeps booting. Its erase mask and that
  of the new image are both still applied (union).
* `tb_get_config()` reads the headers once per bootloader session. Two downloads in the same
  session therefore get the same generation number; the next boot picks the lower page of the
  two. This is upstream behaviour with no security impact, because each download applies the
  union erase again.
* A host that aborts while a page is being erased leaves the bootloader unable to continue until
  it is re-plugged (upstream behaviour, safe).
* The residual power-cut cases R2 and R3 described above.

## Versions

The version shown to users is defined in [version.mk](version.mk) and does not depend on git tags,
so every clone and tarball builds the same string:

    <upstream base>+<fork name>.<fork revision>    e.g.  v2.0-rc7+toboot-strict.1

It appears in the USB product string, after the bootloader-entry reason in parentheses:

    Tomu Bootloader (4) v2.0-rc7+toboot-strict.1

Upstream shows `Tomu Bootloader (4) v2.0-rc7`. Bump `TOBOOT_REVISION` for every release of this
fork, and change `TOBOOT_BASE` when rebasing onto a newer upstream release. The name
`toboot-strict` is set in one place (`TOBOOT_NAME`) and is used for the version string and for
the release file names.

## Building and testing

    make test       # host-side unit tests (needs gcc with ASan/UBSan and make; no git)
    make release    # needs arm-none-eabi-gcc, dfu-suffix (from dfu-util) and python3

`make test` builds the real `toboot/dfu.c` and `toboot/toboot.c` for the host, against a simulated
EFM32 flash controller and 64 KiB of NOR flash ([tests/host/](tests/host/)). It drives them
through the same entry points the USB code uses. Each bootloader session runs in its own process,
so a power cut can be simulated at any point, including in the middle of an erase.

The checks state the security property directly. They do not rely on the bootloader's own notion
of which header is installed:

* nothing is programmed while a protected page still holds data;
* at every possible cut point, every anchored protected page is named by an intact header;
* Toboot's pages are never touched;
* only erased words are programmed, and only into the page erased last.

The tests cover:

* normal V2, V1, legacy and booster downloads;
* every attack listed above;
* headers planted in storage pages (maximum generation, empty mask, masks naming Toboot, the
  target page, or the application's page);
* the generation wrap;
* power cuts at every step of the erase;
* interleaved packets of different transfers;
* randomised request sequences on devices with random planted headers (`TOBOOT_TEST_ITERATIONS`
  and `TOBOOT_TEST_SEED` control these).

The same tests then run against two earlier versions of `dfu.c` kept in
[tests/host/variants/](tests/host/variants/): upstream's, and this fork's first fix (which
applied only the booting header's mask). Both must fail.

`make release` writes to `release/` (not tracked by git):

| File | What |
|---|---|
| `toboot-strict.bin` / `.elf` / `.ihex` | the bootloader itself, for SWD/OpenOCD installation |
| `toboot-strict-boosted.dfu` | self-installing updater, for `dfu-util -D` on a running Toboot |
| `toboot-strict-boosted.bin` | the same without DFU suffix |
| `SHA256SUMS`, `LICENSE`, `LICENSES.md`, `LICENSES/` | checksums and license texts |

The build is reproducible: the same sources and toolchain give the same files, ELF included,
wherever the tree is checked out. `make release` also runs the host tests again (they then
download the new updater image too) and [tests/verify_release.py](tests/verify_release.py).
That script checks:

* the updater contains a byte-identical copy of `toboot-strict.bin`, with the correct length and
  xxHash, laid out the way `booster/main.c` expects;
* the DFU suffix (1209:70b1, CRC) and the product string;
* the bootloader still ends below page 6, as upstream v2.0-rc7 does, so applications placed right
  after Toboot keep working.

Release binaries are meant to be published as release assets, alongside the source tag, rather
than committed.

## Updating a Tomu from upstream Toboot to toboot-strict

> **Risk.** On hardware this bootloader has been through one test, on one Tomu: the update
> from upstream Toboot, `tests/check_dfu_erase.py`, and installing and running an application
> (the tomu-fido2 firmware and its hardware test). Everything else, in particular the erase
> order and its behaviour on power loss, has been tested in simulation only. A failed or
> interrupted bootloader update leaves the key unusable until it is reflashed through SWD
> (see [openocd/](openocd/)). Try it on one expendable key first.
>
> **The update erases your key's secrets.** The updater is installed like any application, so
> the installed application's erase mask is applied: FIDO/OpenPGP credentials are gone. The
> application itself is overwritten too. Re-install and re-register it afterwards.

1. Build (`make release`) or download `toboot-strict-boosted.dfu` and compare its checksum with
   `SHA256SUMS`.
2. Enter the bootloader: short the two outer pads while plugging the key in (see below).
   `dfu-util -l` (or `dmesg`) shows the current version, for example
   `Tomu Bootloader (4) v2.0-rc7`.
3. Install the updater:

       dfu-util -d 1209:70b1 -D release/toboot-strict-boosted.dfu

   dfu-util may report an error at the very end when the device resets; that is expected.
4. The key reboots into the updater ("booster"). The updater checks the embedded image's hash,
   rewrites pages 0 to 5 with toboot-strict, erases its own first page and resets into the new
   bootloader (LEDs blink). This takes well under a second. **Do not unplug the key until the LEDs
   blink.** That moment is the only point where a power loss can brick it.
5. Confirm: `dfu-util -l` and `dmesg` must now show
   `Tomu Bootloader (1) v2.0-rc7+toboot-strict.1` (the number in parentheses is the entry reason
   and may differ).
6. Optionally confirm the fix on the device. With the key in bootloader mode, freshly plugged in,
   run

       python3 tests/check_dfu_erase.py

   It needs pyusb (`pip install pyusb`) and libusb-1.0. On toboot-strict it must print
   `OK: rejected ...; this is toboot-strict`, and nothing is written.

   The probe uses flash page 51 by default. That assumes the security key firmware's layout:
   application in pages 16 to 49, pages 50 to 52 unused, storage in 53 to 63. For other firmware,
   pass `--page P` with a page it does not use (16 to 63). On a *vulnerable* bootloader the probe
   is accepted and **erases that page**. Running it on an upstream bootloader is therefore not a
   routine step, only an optional demonstration, at the cost of that page (and of the
   application, if the page turns out to be in use).

   `--unmapped` probes with block 64 (just past the flash) instead, which writes nothing on
   either bootloader. Upstream accepts the request and only the flash controller then refuses the
   address. That last step is documented hardware behaviour but has not been tried on a device,
   so treat this option as unverified, and use it only on a key you could recover through SWD:
   if the controller wrapped the address instead of refusing it, the probe would erase page 0.
7. Install your application again with `dfu-util -D`.

To go back to upstream, build upstream Toboot (tag v2.0-rc7) and install its boosted updater the
same way.

## Using Toboot

When you insert Tomu, Toboot runs by default.  Some programs (such as the u2f code) set the `TOBOOT_CONFIG_FLAG_AUTORUN` flag, and start running immediately.  To enter Toboot on these devices, short out the two outer pins with tweezers as you insert Tomu:

![Force Entry](media/toboot-force.jpg "Force entry into Toboot")

When Toboot runs, the lights will flash like this:

![Toboot Pattern](media/toboot-mode.gif?raw=true "Toboot Pattern")

You should install dfu-util.  Linux users can find it in your package manager.  Mac users can use Homebrew.  Windows binaries are available from the dfu-util project (see [bin/](./bin)).  Chrome users can use a [web version](https://devanlai.github.io/webdfu/dfu-util/) (but Linux users should make sure the udev permissions are set up correctly first.)

You can show a list of detected devices with `dfu-util --list`.  You can load a new program image with `dfu-util --download`.

## Toboot API

While Toboot supports jumping straight to code, it is also possible to take advantage of more advanced features such as secure sectors and automatic program booting.  This requires setting up a configuration struct located at the correct offset.

More information on the Toboot API is available in [API.md](API.md).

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
1. There is no main application loaded.  This can happen if you've erased the flash, or if you've loaded an invalid binary.  The program's start address must be in flash, and the stack pointer must be in RAM.
1. The board has failed to finish booting three times in a row.  This can happen if you've loaded an invalid program, or if you haven't cleared the watchdog timer.
1. The magic value `0x74624346` is stored in the boot token area, at RAM address 0x20000000.
1. The user shorts the two outer pads together when they apply power AND the program has NOT set TOBOOT_LOCKOUT_MAGIC.

## Installing or Upgrading Toboot

If you have an old toboot that isn't booting after you flashed code, make sure to short pins 1 and 4 as shown above, before plugging tomu in.

(toboot-strict: see [Updating a Tomu from upstream Toboot to toboot-strict](#updating-a-tomu-from-upstream-toboot-to-toboot-strict) above. Upstream's prebuilt files mentioned in its original instructions were removed from this fork; build the images with `make release` or take them from a release.)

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
