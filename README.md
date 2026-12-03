# toboot-strict

toboot-strict is a USB DFU bootloader for the
[Tomu](https://github.com/im-tomu/tomu-hardware) (EFM32HG) that **erases the
whole application area before it installs anything**, and starts a program
only after a complete download. It is a fork of
[Toboot](https://github.com/im-tomu/toboot), made for keys that keep secrets
in flash, such as the security-key firmware
[tomu-fido2](https://github.com/dpiegdon/tomu-fido2).

Repository: <https://github.com/dpiegdon/toboot-strict>

## How it differs from Toboot

Unchanged: firmware is installed with `dfu-util`, without drivers; the USB IDs
(1209:70b1); how the bootloader is entered; and ordinary Tomu applications
(linked at 0x4000) still work.

| | Toboot | toboot-strict |
|---|---|---|
| What a download erases | the pages the installed program names in its header; a host can avoid even that | always everything outside the bootloader (pages 8 to 63) |
| What gets started | whatever is in flash and looks like a program | only a program whose download was completed |
| Where programs go | any page, several programs, the newest wins | one program: at 0x4000 (Toboot programs) or at 0x2000 (toboot-strict programs, 8 KiB more room) |
| Data kept across an update | pages left out of the erase mask | nothing |
| RAM at reset | kept | cleared |
| USB product string | `Tomu Bootloader (N) v2.0-rc7` | `toboot-strict (N) v3.0` |

Toboot applications linked anywhere else than 0x4000, and applications that
rely on erase masks or on several installed programs, do not work.

## Why: the threat model

A security key keeps secrets in flash. Anyone who holds the key can enter the
bootloader and install a firmware of their own, and that firmware can read the
whole flash. So the bootloader must make sure the secrets are gone before
foreign code runs.

The attacker has the key in hand, can enter the bootloader, send arbitrary USB
requests, and remove power at any moment. Through the application's normal
interface they can also make it store data of their choice in flash. Their
goal is to read the secrets, or to change them (for example to reset a PIN
retry counter), without the erase.

Toboot does not hold against that: a host can write pages without erasing
anything, replace the erase mask with one of its own, or cut power at the
right moment. toboot-strict follows one rule instead, with nothing an image
or a host can configure: erase everything first, verify it is blank, then
write, and mark the program as startable last.

Out of scope: reading flash through the debug port (the application must lock
it; tomu-fido2 does), fault injection and invasive attacks.

[DESIGN.md](DESIGN.md) has the exact rules and what happens at a power cut at
each point.

## Using it

### Entering the bootloader

Short the two outer pads with tweezers while plugging the Tomu in:

![Force entry](media/toboot-force.jpg "Force entry into the bootloader")

The LEDs then alternate red and green:

![Bootloader pattern](media/toboot-mode.gif?raw=true "Bootloader pattern")

`dfu-util -l` and `dmesg` show `toboot-strict (N) v3.0`;
N is the reason the bootloader was entered (see [API.md](API.md)). A key
without a program, or after an interrupted download, comes up in the
bootloader by itself.

### Installing a program

    dfu-util -d 1209:70b1 -D program.dfu

**This erases the installed program and everything it stored**, also when the
new program is the same as the old one. The erase takes a little over a
second; then the program is written, the key resets and the program starts.
If the download is interrupted, nothing is installed and the key stays in the
bootloader; download again.

### Installing or updating the bootloader

The bootloader cannot rewrite itself. An updater is installed like a program,
replaces the bootloader when it runs, and removes itself. The same file works
on Toboot and on every version of toboot-strict.

> **A power loss while the updater rewrites the bootloader (about a second)
> leaves a key that only an SWD probe can revive** (see [openocd/](openocd/)).
> The update also erases the installed program and its data.

1. Take `toboot-strict-boosted.dfu` of a released version from
   [dist/](dist/), or build it (`release/toboot-strict-boosted.dfu`, see
   below), and compare its checksum with `SHA256SUMS`.
2. Enter the bootloader and install the updater:

       dfu-util -d 1209:70b1 -D toboot-strict-boosted.dfu

   (`make install` does this with the newest version in `dist/`.)
   dfu-util may report an error at the very end, when the key resets.
3. **Do not unplug the key until the LEDs alternate again**, a second or two
   later.
4. `dfu-util -l` now shows `toboot-strict (N) v3.0`.
   Install your program.

A Tomu that has never had Toboot (it runs the SiLabs AN0042 serial bootloader,
or nothing) gets `toboot-strict.bin` through SWD, see [openocd/](openocd/), or
`toboot-strict-boosted.bin` through the serial bootloader.

### Going back to Toboot

Install Toboot's own updater, `prebuilt/toboot-boosted.dfu` from its
repository, the same way. It erases the installed program and its data, and
brings back the weaknesses described above.

### Writing programs for it

* An ordinary Tomu program, linked at 0x4000, needs no change. It must leave
  the page at 0x2000 alone.
* A program can instead be linked at 0x2000, which gives it 8 KiB more. It
  needs a toboot-strict header and does not run under Toboot.
* The bootloader starts a program with the watchdog running (about 65 ms).
  Feed it or switch it off first thing: `*(uint32_t *)0x40088000 = 0;`
* A program that should start at power-on, without the bootloader showing
  first, sets `TOBOOT_CONFIG_FLAG_AUTORUN` in its header.

[API.md](API.md) is the specification: headers, the boot decision, the boot
token, and the ways into the bootloader.

## Fine print

### Building and testing

    make test       # host tests; needs gcc with ASan/UBSan and make
    make release    # needs arm-none-eabi-gcc, dfu-suffix (from dfu-util) and python3
    make dist       # the same, then stores the images in dist/ (when tagging a version)
    make install    # installs the newest bootloader in dist/ with dfu-util

`make release` runs the tests and writes the images to `release/`:

| File | What |
|---|---|
| `toboot-strict-boosted.dfu` | the updater, for `dfu-util -D` |
| `toboot-strict-boosted.bin` | the same without DFU suffix, for the AN0042 serial bootloader |
| `toboot-strict.bin`, `.elf`, `.ihex` | the bootloader alone, for SWD |
| `SHA256SUMS`, license files | checksums and what a distributor has to ship |

The build is reproducible: the same sources and toolchain give the same
files. Another toolchain can give a different, untested bootloader, so the
images that were tested for each released version are kept in
[dist/](dist/README.md).

The host tests run the bootloader's real download and boot code against a
simulated flash, with power cuts at every flash operation, and check
independently that nothing is written before everything is erased and that
nothing incomplete can start. The same tests run against Toboot's code and
must fail there. [TESTING.md](TESTING.md) describes them, a script that checks
the rules on a real key (`tests/hw/check_dfu_erase.py`), and a test plan for
hardware.

### Versioning

Versions are `v<major>.<minor>`. The numbering is this fork's own and
starts at v3.0, to stay clear of Toboot's v2.0 release candidates. The version is set in [version.mk](version.mk), not
taken from git, so every clone and tarball builds the same string. It appears
in the USB product string, as the release tag and as the directory name under
`dist/`. An earlier version of the fork was never released; it showed
`Tomu Bootloader (N) v2.0-rc7+toboot-strict.1`.
[CHANGELOG.md](CHANGELOG.md) lists what changed in each version.

A release is one commit that sets the version and adds the images built from
it to `dist/` (`make dist`); that commit gets the tag once the images have
been tested on a key.

### Licensing and origin

toboot-strict is a fork of [Toboot](https://github.com/im-tomu/toboot) by Sean
Cross and contributors, taken at commit `a0b00ae` (master after v2.0-rc7).
The USB stack, the start-up code and the updater are Toboot's; the download
rules, the boot decision and the tests are new.

The whole is distributed under the GNU General Public License, version 3
([LICENSE](LICENSE)); `src/toboot-api.h` is Apache-2.0, and several files
carry their own compatible notices. [LICENSES.md](LICENSES.md) has the
file-by-file list, what a distributor of source and binaries has to do, and
the open questions.
