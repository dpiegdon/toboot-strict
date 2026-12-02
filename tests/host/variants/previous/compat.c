/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * The previous fix (variants/previous/dfu.c) called tb_config_page(), which
 * the current toboot.c no longer has.  It returned the page of the header
 * tb_get_config() selected, or 64 for the synthesised legacy header.
 */
#include <stdint.h>
#include "toboot-api.h"
#include "toboot-internal.h"
#include "sim.h"

uint32_t tb_config_page(void);

uint32_t tb_config_page(void)
{
    uintptr_t off = (uintptr_t)tb_get_config() - (uintptr_t)sim_flash;
    return off < FLASH_SIZE ? off / PAGE_SIZE : 64;
}
