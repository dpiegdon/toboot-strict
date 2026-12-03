// Modified 2026 for toboot-strict by David Piegdon <dgit@piegdon.de>:
// flash is no longer written in the background.  See CHANGELOG.md.

#include "mcu.h"
#include "dfu.h"
#include "usb_dev.h"

__attribute__((noreturn))
void updater(void) {
    usb_init();
    dfu_init();

    while (dfu_getstate() != dfuMANIFEST_WAIT_RESET)
        // Wait for firmware download
        watchdog_refresh();

    // Let the watchdog reset the system
    while(1);
}
