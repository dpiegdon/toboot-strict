# Released images

One directory per released version, named after the version (for example
`v2.0-rc7+toboot-strict.2/`), holding the images that were built and tested
for that version:

| File | What |
|---|---|
| `toboot-strict-boosted.dfu` | the updater, for `dfu-util -D` |
| `toboot-strict-boosted.bin` | the same without DFU suffix, for the AN0042 serial bootloader |
| `toboot-strict.bin` | the bootloader alone, for SWD |
| `SHA256SUMS` | checksums of the three |
| `BUILDINFO` | the compiler and linker that built them |

They are kept in git because the same sources built with another compiler
give a different bootloader, which nobody has tested, and a bootloader that
does not work can only be replaced through SWD. Use the stored images of a
version rather than your own build unless you intend to test it yourself.

A directory is added when a version is tagged: `make dist` builds the
images, runs the tests and stores the result here. It refuses to replace
stored images with different ones (`FORCE=1` overrides that).
