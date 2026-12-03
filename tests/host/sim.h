/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Simulated EFM32HG flash controller, flash image, USB request layer and
 * security oracle for the host-side unit tests of toboot/dfu.c.
 */
#ifndef HOST_SIM_H
#define HOST_SIM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define FLASH_SIZE   65536u
#define PAGE_SIZE    1024u
#define NUM_PAGES    64u
#define APP_PAGE     8u                       /* first page of the application area */
#define APP_BASE     (APP_PAGE * PAGE_SIZE)
#define APP_SIZE     (FLASH_SIZE - APP_BASE)
#define APP_BLOCKS   (NUM_PAGES - APP_PAGE)   /* 56 */
#define APP_MASK     (~0ull << APP_PAGE)

#define HDR_OFFSET   0x94u
#define HDR_SIZE     24u
#define GEN_OFFSET   4u     /* offsetof(struct toboot_configuration, reserved_gen) */
#define START_OFFSET 6u
#define HASH_OFFSET  20u    /* offsetof(struct toboot_configuration, reserved_hash) */
#define HASH_SEED    0x037a5cf1u
#define V2_MAGIC     0x907070b2u      /* Toboot */
#define STRICT_MAGIC 0x57c7b002u      /* toboot-strict.2 */
#define PAGE16_MARKER 0x5167b016u    /* commit word of a page-16 program */
#define RAM_START    0x20000008u
#define RAM_END      0x20002000u

/* The header magic of the images the bootloader under test installs at page
 * 8: STRICT_MAGIC for the current sources, V2_MAGIC for the earlier
 * versions in variants/ (Makefile), which only install Toboot images. */
#ifndef APP_MAGIC
#define APP_MAGIC STRICT_MAGIC
#endif

#define MAX_OPS      200000
#define MAX_MSGS     12
#define MAX_GOOD     8

struct flash_op {
    uint8_t  kind;      /* 'E' erase, 'P' program */
    uint8_t  page;
    uint16_t session;
    uint32_t addr;
    uint32_t data;      /* programmed value */
    int      request;   /* index of the USB request during which it happened */
};

/* What a session that ends while a page erase is in progress leaves in that
 * page (a power cut during the erase): erased; unchanged; every byte ORed
 * with a random byte; or (CUT_BITS) every bit independently set to 1 with
 * probability cut_q, which mostly keeps a header intact.  And what a power
 * cut at a program operation (cut_at_op) leaves in that word: the new value
 * (CUT_ERASED), the old value (CUT_OLD), or the new value with some bits
 * still as before (cut_program_bits, or pseudo-random bits if that is 0). */
enum cut_mode { CUT_ERASED, CUT_OLD, CUT_PARTIAL, CUT_BITS };

/*
 * Everything that must survive a simulated power cycle lives here, in memory
 * shared between the test process and the forked processes that each run
 * one bootloader session (fresh static state in dfu.c / toboot.c, as after a
 * reset).
 */
struct world {
    uint8_t flash[FLASH_SIZE];
    uint8_t original[FLASH_SIZE];   /* flash content when the test started */

    /* Oracle: application pages holding data from before the current
     * download (see sim.c) */
    uint64_t stale;
    /* Host view of the current download */
    bool     host_active;           /* blocks 0..host_next-1 sent and accepted */
    bool     host_unknown;          /* raw packets: content not known exactly */
    bool     complete_unknown;      /* such a download was completed: I3 can only
                                       check that some download was completed */
    unsigned host_next;
    unsigned host_base;             /* page of block 0 (8 or 16) */
    uint8_t  host_img[APP_SIZE];
    /* App-area contents that may be bootable: the original one, and every
     * download the host completed */
    int      ngood;
    uint8_t  good[MAX_GOOD][APP_SIZE];

    /* Power cut model */
    enum cut_mode cut_mode;
    int      cut_at_op;             /* end the session at this op index (-1: never) */
    uint32_t cut_program_bits;
    double   cut_q;
    int      cut_at_request;        /* end the session before this request of it (-1: never) */
    int      session_requests;      /* requests in the current session */
    uint32_t cut_program_value;     /* what a cut program op left (for the tests) */
    int      erasing;               /* page whose erase is in progress, -1 if none */
    int      erases_since_boundary; /* erases in the current download */
    uint8_t  pcount[FLASH_SIZE / 4];/* programs of each word since its last erase */
    uint8_t  erase_old[PAGE_SIZE];  /* its content before the erase */
    /* Fault injection: an erase of this page leaves it unchanged (-1: none);
     * a program of this address stores 0 instead (0: none) */
    int      fail_erase_page;
    uint32_t fail_program_addr;
    uint32_t fail_stuck_addr;       /* a program of this address changes nothing */
    bool     fail_busy_forever;     /* the flash controller never finishes a word write */

    int      session;
    int      request;               /* USB requests so far (all sessions) */
    int      req_max_erases;        /* most erases started in one request */
    int      req_max_programs;      /* most words programmed in one request */

    /* Operation log */
    int      nops;
    struct flash_op ops[MAX_OPS];

    /* Results */
    int      violations;
    int      vclass[7];             /* by invariant: [1..6] I1..I6, [0] MSC misuse */
    char     vmsg[MAX_MSGS][240];
    int      failures;
    char     fmsg[MAX_MSGS][240];
    int      crashes;

    /* Values a session hands back to the test (sessions run in a child) */
    int      out_state;
    int      out_status;
    int      out_n;

    /* Coverage counters for the randomised test */
    long     n_erase, n_program, n_block_ok, n_complete, n_cut;
};

extern struct world *W;
extern uint8_t *sim_flash;   /* == W->flash; used by TB_FLASH_ADDR() */

/* World setup (test process) */
void world_reset(void);
void world_snapshot_original(void);
uint32_t xxh32_hdr(const uint8_t *hdr);
unsigned oracle_block0_page(const uint8_t *b0); /* where block 0 goes, 0: refused */
unsigned oracle_boot_page(void);    /* the oracle's boot decision: 8, 16 or 0 */

void violation(const char *fmt, ...);
void failure(const char *fmt, ...);
#define CHECK(cond, ...) do { if (!(cond)) failure(__VA_ARGS__); } while (0)

/* Session control (test process): runs fn in a fresh "boot". */
void session(void (*fn)(void *), void *arg);

/* Inside a session */
void sim_step(void);            /* advance time by one tick, run pending IRQ */
void sim_steps(int n);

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
int  last_status(void);                    /* bStatus of the last GETSTATUS */
int  last_poll_timeout(void);

#endif
