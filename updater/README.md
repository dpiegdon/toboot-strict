Booster: the Toboot Updater
===========================

Toboot cannot update itself, because a partial flash would result in an unbootable system.

`Booster` is used to guide the installation of Toboot.  By appending a new version of Toboot to the end of Booster, we can create a program to update Toboot itself.

Usage
-----

First, compile booster.  Then, append the application header, and finally append the application itself.  This can be accomplished with `make-booster`.

````sh
cd src/
make
cd ../updater/
make
gcc make-booster.c -o make-booster
./make-booster ../src/toboot.bin toboot-booster.bin
````

The resulting `toboot-booster.bin` can be flashed with Toboot itself, or can be loaded using the legacy serial bootloader.

Design
------

Booster uses xxHash to verify the application is loaded correctly.  It also needs to know how many bytes to load.  To do this, it looks at the `booster_data` struct, which has the following format:

````c++
struct booster_data
{
    uint32_t payload_size;  // Number of bytes to flash
    uint32_t xxhash32;      // A hash of the entire program to be loaded
    uint32_t payload[0];    // The contents of the firmware to build
};
````

The `payload_size` value indicates the number of bytes to write.  Ideally it's a multiple of four.

The `xxhash32` is the result of a 32-bit xxHash operation.  The seed is defined in booster.h as `BOOSTER_SEED`, and is `0x68d9d190L`.

Finally, `payload` is an array of uint32 values.

The `struct booster_data` object is placed directly following the program image.  The `make-booster` program copies the contents of `booster.bin` to a new file, then appends `struct booster_data` to the end.  That way, all `booster` has to do is refer to the contents of the struct in order to program the data.

As a happy coincidence, if `struct booster_data` is not populated (i.e. if you just flash the raw `booster.bin` to a device), then `xxhash32` will not be valid and `booster.bin` will simply reset the device.

toboot-strict
-------------

Changes in this fork (see CHANGELOG.md):

* The updater is linked at 0x4000 with a Toboot V2 header naming page 16. Upstream Toboot,
  toboot-strict.1 and toboot-strict 3.0 all install such a program at page 16, so one file
  updates all of them. toboot-strict 3.0 erases the whole application area before it installs it.
* Before it writes anything it checks the payload: 1024 to 8192 bytes (it must fit into pages
  0 to 7), an initial stack pointer in RAM and a reset vector inside the payload, and the
  xxHash. `make-booster` refuses payloads that would fail these checks.
* Before it erases anything it turns the watchdog off and makes sure it is off: it enables the
  low-energy interface clock, writes CTRL = 0 and then waits for several watchdog periods
  (about half a second). A watchdog that is still running resets the key during that wait,
  before anything is written; after three such starts the bootloader stays in DFU mode (entry
  reason 2). It does not wait for WDOG_SYNCBUSY after the write: clearing EN halts the
  synchronisation, and the flag can stay set for ever (the first release of toboot-strict 3.0
  did wait, and therefore never installed anything on hardware). Rewriting the bootloader takes longer than the watchdog period, so
  a watchdog reset in the middle would brick the key.
* It erases all eight bootloader pages (0 to 7), also those after the payload, so nothing a
  previous program left there survives, and writes only the payload (it used to copy whole
  pages, including whatever flash followed the payload).
* At the end it erases its own first page and resets. As upstream, this code runs from flash,
  from the page it erases: after the erase the CPU faults on erased flash and locks up, and the
  lock-up resets the chip. The boot token it set makes the bootloader start in DFU mode.
* Payload format and seed are unchanged, so `make-booster` also wraps other Toboot builds.
