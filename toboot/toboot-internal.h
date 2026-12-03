// Modified 2026 for toboot-strict by David Piegdon <dgit@piegdon.de>:
// fixed layout, V1 support removed.  See CHANGELOG.md.

#ifndef TOBOOT_INTERNAL_H_
#define TOBOOT_INTERNAL_H_

#include <stdint.h>

/// This describes the structure that allows the OS to communicate
/// with the bootloader.  It keeps track of how many times we've
/// tried booting, as well as a magic value that tells us to enter
/// the bootloader instead of booting the app.
/// It also keeps track of the board model.
__attribute__((section(".boot_token"))) extern struct toboot_runtime boot_token;

enum bootloader_reason
{
  NOT_ENTERING_BOOTLOADER = 0,
  BOOT_TOKEN_PRESENT = 1,
  BOOT_FAILED_TOO_MANY_TIMES = 2,
  NO_PROGRAM_PRESENT = 3,
  BUTTON_HELD_DOWN = 4,
  COLD_BOOT_CONFIGURATION_FLAG = 5,
};

extern enum bootloader_reason bootloader_reason;

/// toboot-strict: fixed flash layout.  Pages 0..7 hold the bootloader,
/// pages 8..63 the application.  An application starts at page 8 (toboot-
/// strict header) or at page 16 (Toboot V2 header with start 16, V1 header
/// naming page 16, or no header).  See API.md.
#define TB_PAGE_SIZE      1024u
#define TB_FLASH_PAGES    64u
#define TB_APP_PAGE       8u
#define TB_APP_START      (TB_APP_PAGE * TB_PAGE_SIZE)     // 0x2000
#define TB_APP16_PAGE     16u
#define TB_APP16_START    (TB_APP16_PAGE * TB_PAGE_SIZE)   // 0x4000
#define TB_HEADER_OFFSET  0x94u
/// Written to 0x2000 (the first word of page 8) as the last word of a
/// complete page-16 download; a page-16 program is only started if it is
/// there.  Not a valid stack pointer, and it has bits set (30, 28) that no
/// RAM address has, so it cannot arise from a stack pointer at 0x2000 by
/// clearing bits.
#define TB_PAGE16_MARKER  0x5167b016u

/// Toboot V1 header values, for page-16 programs
#define TOBOOT_V1_CFG_MAGIC_MASK 0xffff
#define TOBOOT_V1_CFG_MAGIC      0x70b0
#define TOBOOT_V1_APP_MAGIC_MASK 0xffff
#define TOBOOT_V1_APP_MAGIC      0x6fb0
#define TOBOOT_V1_APP_PAGE_SHIFT 16

uint32_t tb_config_hash(const struct toboot_configuration *cfg);
void tb_sign_config(struct toboot_configuration *cfg);
unsigned tb_image_page(const uint32_t *image);
const struct toboot_configuration *tb_get_config(void);

#endif /* TOBOOT_INTERNAL_H_ */
