/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Simulated EFM32HG flash controller, flash image and security oracle for
 * the host-side unit tests of toboot/dfu.c.
 */
#ifndef HOST_SIM_H
#define HOST_SIM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define FLASH_SIZE   65536u
#define PAGE_SIZE    1024u
#define NUM_PAGES    64u

/* Must match the --defsym values in the Makefile (see there). */
#define FIRST_FREE_PAGE 6u

#define V2_MAGIC     0x907070b2u
#define HASH_SEED    0x037a5cf1u
#define HDR_OFFSET   0x94u
#define HASH_OFFSET  20u    /* offsetof(struct toboot_configuration, reserved_hash) */

#define MAX_OPS      200000
#define MAX_MSGS     12

struct flash_op {
    uint8_t  kind;      /* 'E' erase, 'P' program */
    uint8_t  page;
    uint16_t session;
    uint32_t addr;
};

/*
 * Everything that must survive a simulated power cycle lives here, in memory
 * shared between the test process and the forked processes that each run
 * one bootloader session (fresh static state in dfu.c / toboot.c, as after a
 * reset).
 */
struct world {
    uint8_t flash[FLASH_SIZE];
    uint8_t original[FLASH_SIZE];   /* flash content when the test started */

    /* Oracle state */
    uint64_t secrets;       /* protected pages that still hold their data */
    uint64_t anchored;      /* protected pages named by a header at or below them */
    uint64_t residual;      /* protected pages lost to the documented residuals */
    uint64_t initial_prot;  /* protected at the first session and not erased since */
    int      erasing;       /* page whose erase is in progress, -1 if none */
    bool     erasing_exempt;/* ... and it is only protected by its own header */
    int      last_erased;   /* page of the most recent erase, -1 if none */
    int      session;

    /* Operation log */
    int      nops;
    struct flash_op ops[MAX_OPS];

    /* Results */
    int      violations;
    char     vmsg[MAX_MSGS][200];
    int      failures;
    char     fmsg[MAX_MSGS][200];
    int      crashes;

    /* Values a session hands back to the test (sessions run in a child) */
    int      out_state;
    int      out_mark;

    /* Coverage counters for the randomised test */
    long     n_erase, n_program, n_block_ok, n_manifest;
};

extern struct world *W;
extern uint8_t *sim_flash;   /* == W->flash; used by TB_FLASH_ADDR() */

/* World setup (test process) */
void world_reset(void);
void world_snapshot_original(void);
uint32_t xxh32_hdr(const uint8_t *hdr);

/* Oracle helpers */
uint64_t oracle_selected_mask(int *page_out);
uint64_t oracle_named(int except_page);
bool header_valid_at(unsigned page);
void violation(const char *fmt, ...);
void failure(const char *fmt, ...);
#define CHECK(cond, ...) do { if (!(cond)) failure(__VA_ARGS__); } while (0)

/* Session control (test process): runs fn in a fresh "boot" of Toboot. */
void session(void (*fn)(void *), void *arg);

/* Inside a session */
void sim_step(void);            /* advance time by one tick, run pending IRQ */
void sim_steps(int n);
bool sim_quiescent(void);

/* USB control requests, as usb_dev.c turns them into dfu.c calls */
bool usb_dnload(unsigned wValue, const uint8_t *data, unsigned wLength);
int  usb_getstatus(uint8_t *status_out);   /* returns bState */
int  usb_getstate(void);
bool usb_abort(void);
bool usb_clrstatus(void);
/* A raw dfu_download() call with arbitrary arguments */
bool raw_dfu_download(unsigned blockNum, unsigned blockLength,
                      unsigned packetOffset, unsigned packetLength,
                      const uint8_t *data);

/* dfu-util-like helpers */
int  poll_until_settled(int max_polls);    /* returns final bState */
int  dfu_util_download(const uint8_t *img, size_t len);  /* returns bState */

#endif
