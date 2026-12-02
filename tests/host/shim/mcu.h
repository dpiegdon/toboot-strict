/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Host replacement for toboot/mcu.h, used only by the unit tests in
 * tests/host.  It provides exactly the registers, constants and helpers that
 * toboot/dfu.c uses, backed by the flash-controller model in sim.c.
 * Register values are copied from toboot/mcu.h (EFM32HG).
 *
 * Every access to MSC goes through sim_msc_sync() first, which lets the model
 * act on the previous register write (a command written to WRITECMD, an
 * interrupt flag cleared through IFC) before the code under test continues.
 */
#ifndef HOST_SHIM_MCU_H
#define HOST_SHIM_MCU_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    uint32_t WRITECTRL;
    uint32_t WRITECMD;
    uint32_t ADDRB;
    uint32_t WDATA;
    uint32_t STATUS;
    uint32_t IF;
    uint32_t IFC;
    uint32_t IEN;
    uint32_t LOCK;
} sim_msc_regs_t;

typedef struct {
    uint32_t OSCENCMD;
    uint32_t STATUS;
} sim_cmu_regs_t;

extern sim_msc_regs_t sim_msc;
extern sim_cmu_regs_t sim_cmu;
void sim_msc_sync(void);
void sim_nvic_enable(int irq);

#define MSC (sim_msc_sync(), &sim_msc)
#define CMU (&sim_cmu)

#define MSC_WRITECTRL_WREN          (0x1UL << 0)
#define MSC_WRITECMD_LADDRIM        (0x1UL << 0)
#define MSC_WRITECMD_ERASEPAGE      (0x1UL << 1)
#define MSC_WRITECMD_WRITEONCE      (0x1UL << 3)
#define MSC_STATUS_BUSY             (0x1UL << 0)
#define MSC_STATUS_LOCKED           (0x1UL << 1)
#define MSC_STATUS_INVADDR          (0x1UL << 2)
#define MSC_STATUS_WORDTIMEOUT      (0x1UL << 4)
#define MSC_STATUS_ERASEABORTED     (0x1UL << 5)
#define MSC_IF_ERASE                (0x1UL << 0)
#define MSC_IF_WRITE                (0x1UL << 1)
#define MSC_IFC_ERASE               (0x1UL << 0)
#define MSC_IFC_WRITE               (0x1UL << 1)
#define MSC_IEN_ERASE               (0x1UL << 0)
#define MSC_IEN_WRITE               (0x1UL << 1)
#define MSC_UNLOCK_CODE             0x1B71

#define CMU_OSCENCMD_AUXHFRCOEN     (0x1UL << 4)
#define CMU_STATUS_AUXHFRCORDY      (0x1UL << 5)

#define MSC_IRQn 15
#define NVIC_EnableIRQ(irq) sim_nvic_enable(irq)

/* On the device this feeds the watchdog; here it lets simulated time pass. */
static inline void watchdog_refresh(void)
{
    sim_msc_sync();
}

#endif /* HOST_SHIM_MCU_H */
