// Modified 2026 for toboot-strict by David Piegdon <dgit@piegdon.de>:
// fixed layout: a program at page 8 (toboot-strict header) or at page 16
// (Toboot V2/V1/legacy); no scanning for headers, no generation numbers,
// no erase masks.  See CHANGELOG.md and API.md.

#include "toboot-api.h"
#include "toboot-internal.h"

#define XXH_NO_LONG_LONG
#define XXH_FORCE_ALIGN_CHECK 0
#define XXH_FORCE_NATIVE_FORMAT 0
#define XXH_PRIVATE_API
#include "xxhash.h"

// Flash is mapped at address 0, so a flash offset is also its address.  The
// host-side unit tests (tests/host) define this to point into a simulated
// flash image instead; the device build is unaffected.
#ifndef TB_FLASH_ADDR
#define TB_FLASH_ADDR(offset) (offset)
#endif

#define HEADER(image) ((const struct toboot_configuration *)&(image)[TB_HEADER_OFFSET / 4])

uint32_t tb_config_hash(const struct toboot_configuration *cfg) {
    return XXH32(cfg, sizeof(*cfg) - 4, TOBOOT_HASH_SEED);
}

void tb_sign_config(struct toboot_configuration *cfg) {
    cfg->reserved_hash = tb_config_hash(cfg);
}

// The page a program belongs at, judged from its first page `image`
// (vector table, then the header at 0x94): 8 for a toboot-strict header
// with start 8, 16 for a Toboot V2 header with start 16, a V1 header naming
// page 16 or no header at all; 0 for anything else, and for an initial stack
// pointer outside RAM or a reset vector outside the program's own part of
// the application area (from its first page to the end of flash).
// Header hashes are not checked here (see tb_get_config()).
unsigned tb_image_page(const uint32_t *image) {
    extern uint32_t __ram_start__;
    extern uint32_t __ram_end__;
    extern uint32_t __app_end__;
    const struct toboot_configuration *cfg = HEADER(image);
    uint32_t v1 = image[0x98 / 4];
    unsigned page = TB_APP16_PAGE;

    if (cfg->magic == TOBOOT_STRICT_MAGIC)
        page = cfg->start == TB_APP_PAGE ? TB_APP_PAGE : 0;
    else if (cfg->magic == TOBOOT_V2_MAGIC)
        page = cfg->start == TB_APP16_PAGE ? TB_APP16_PAGE : 0;
    else if ((v1 & TOBOOT_V1_APP_MAGIC_MASK) == TOBOOT_V1_APP_MAGIC &&
             ((v1 >> TOBOOT_V1_APP_PAGE_SHIFT) & 0xff) != TB_APP16_PAGE)
        page = 0;
    if (image[0] < (uint32_t)&__ram_start__ || image[0] > (uint32_t)&__ram_end__ ||
        image[1] < page * TB_PAGE_SIZE || image[1] >= (uint32_t)&__app_end__)
        return 0;
    return page;
}

// The configuration of the installed program; its `start` is the page to
// boot (8 or 16), or 0 if there is nothing to boot.
//  - If the first word of page 8 is TB_PAGE16_MARKER (written last by a
//    complete page-16 download), the program at page 16 is checked.
//  - Otherwise page 8 is checked.
// Each program must pass tb_image_page() for its own page, and a header with
// a magic must carry a correct hash.  V1 and legacy programs get the
// configuration upstream Toboot gives them.
const struct toboot_configuration *tb_get_config(void) {
    static const struct toboot_configuration none;
    static struct toboot_configuration legacy;
    const uint32_t *p8 = (const uint32_t *)TB_FLASH_ADDR(TB_APP_START);
    const uint32_t *p = p8;
    unsigned page = TB_APP_PAGE;

    if (p8[0] == TB_PAGE16_MARKER) {
        p = (const uint32_t *)TB_FLASH_ADDR(TB_APP16_START);
        page = TB_APP16_PAGE;
    }
    if (tb_image_page(p) != page)
        return &none;
    if (HEADER(p)->magic == TOBOOT_STRICT_MAGIC || HEADER(p)->magic == TOBOOT_V2_MAGIC)
        return HEADER(p)->reserved_hash == tb_config_hash(HEADER(p)) ? HEADER(p) : &none;

    // V1 or legacy at page 16: interrupts enabled, no autorun, and the V1
    // lock-out of the pad entry, as upstream.
    legacy.start = TB_APP16_PAGE;
    legacy.config = TOBOOT_CONFIG_FLAG_ENABLE_IRQ;
    if ((p[TB_HEADER_OFFSET / 4] & TOBOOT_V1_CFG_MAGIC_MASK) == TOBOOT_V1_CFG_MAGIC)
        legacy.lock_entry = TOBOOT_LOCKOUT_MAGIC;
    return &legacy;
}

// The bootloader's own header, as in upstream Toboot.  Only for tools that
// identify a Toboot image by it; the bootloader never reads it.
__attribute__ ((used, section(".toboot_configuration"))) struct toboot_configuration toboot_configuration = {
    .magic = TOBOOT_V2_MAGIC,
    // Upstream: the V1 application magic, so that a V1 bootloader treated
    // this image as valid.
    .reserved_gen = TOBOOT_V1_APP_MAGIC,
    .start = 0,
    .config = 0,
    .lock_entry = 0,
    .erase_mask_lo = 0,
    .erase_mask_hi = 0,
    .reserved_hash = 0,
};
