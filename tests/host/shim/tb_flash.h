/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Forced into the host build of toboot/toboot.c: flash offsets are resolved
 * against the simulated flash image instead of address 0 (see TB_FLASH_ADDR
 * in toboot.c).
 */
#include <stdint.h>
extern uint8_t *sim_flash;
#define TB_FLASH_ADDR(offset) ((uintptr_t)sim_flash + (uint32_t)(offset))
