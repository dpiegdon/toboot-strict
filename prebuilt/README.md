# Prebuilt images

toboot-strict does not keep binaries in the source tree. Upstream Toboot kept
its v2.0-rc7 images here; they were removed from this fork because they
contain the erase-mask bypass described in the top-level README.

To get toboot-strict images, either

* download them from the release assets of the toboot-strict release you want
  (with `SHA256SUMS`), built from the tagged source, or
* build them yourself with `make release` (see the top-level README). The
  images are written to `release/`.

File formats produced by `make release`:

* `toboot-strict.bin`: raw image of the bootloader (for OpenOCD/SWD, or for
  Booster).
* `toboot-strict.elf`: the same with symbols, for gdb/OpenOCD.
* `toboot-strict.ihex`: Intel hex of the same.
* `toboot-strict-boosted.bin` / `.dfu`: self-installing updater (Booster plus
  the bootloader), to be loaded with `dfu-util -D` onto a running Toboot
  (upstream, toboot-strict.1 or toboot-strict.2 and later).
