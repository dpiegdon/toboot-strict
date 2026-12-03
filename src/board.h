// Modified 2026 for toboot-strict by David Piegdon <dgit@piegdon.de>:
// USB product string.  See CHANGELOG.md.

#ifndef BOARD_H_
#define BOARD_H_

// Board-specific settings

#define TOBOOT_BOARD_TOMU      0x23 // The original Tomu board
#define TOBOOT_BOARD_BAM_03    0xb3 // Buddy-Fox A-10C UFC Controller

#ifndef TOBOOT_BOARD
#    define TOBOOT_BOARD TOBOOT_BOARD_TOMU
#endif

#if TOBOOT_BOARD == TOBOOT_BOARD_TOMU
// Red LED at PB7
#    define LED0_PORT 1
#    define LED0_PIN 7
// Green LED at PA0
#    define LED1_PORT 0
#    define LED1_PIN 0
// Bootloader is forced by a short between CAP1A (PC1) and CAP0B (PE12)
#    define BUTTON_DRIVE_PORT 2
#    define BUTTON_DRIVE_PIN 1
#    define BUTTON_SENSE_PORT 4
#    define BUTTON_SENSE_PIN 12
// USB identifiers
#    define VENDOR_ID                 0x1209    // pid.codes
#    define PRODUCT_ID                0x70b1    // Assigned to Tomu project
// toboot-strict: was "Kosagi", the makers of Toboot.
#    define MANUFACTURER_NAME         TOBOOT_NAME
// toboot-strict: "toboot-strict (N) <version>", N being the entry reason;
// TOBOOT_NAME and GIT_VERSION come from ../version.mk via the Makefile.
#    define PRODUCT_NAME              TOBOOT_NAME u" (0) " GIT_VERSION
#    define REASON_OFFSET             (sizeof(TOBOOT_NAME) / 2 + 1) // index of reason code in product name
// USB features
// toboot-strict: no WebUSB.  Toboot announced the landing page
// "dfu.tomu.im", the Tomu project's web flashing tool.
#    define ENABLE_WCID
#elif TOBOOT_BOARD == TOBOOT_BOARD_BAM_03
// Master Caution LED at PD7
#    define LED0_PORT 3
#    define LED0_PIN 7
// Master Caution button is between PB11 and PA2
#    define BUTTON_DRIVE_PORT 1
#    define BUTTON_DRIVE_PIN 11
#    define BUTTON_SENSE_PORT 0
#    define BUTTON_SENSE_PIN 2
// USB identifiers
#    define VENDOR_ID                 0x10c4    // Silicon Labs
#    define PRODUCT_ID                0x8c8b    // Assigned to Bamseco Oy
#    define MANUFACTURER_NAME         u"Bamseco Oy"
#    define PRODUCT_NAME              u"Buddy-Fox A-10C UFC Bootloader"
// USB features
#    define ENABLE_WEBUSB
#    define LANDING_PAGE_URL          "www.buddy-fox.com/fw-bam-03/"
#    define ENABLE_WCID
#else
#    error "Unknown board!"
#endif

#endif // BOARD_H_
