/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Simulated EFM32HG flash controller (MSC) and flash, the USB request layer
 * of usb_dev.c, and the oracle that checks every flash operation and every
 * possible power cut against the security invariants.
 *
 * Model of the MSC, as far as the code under test relies on it:
 *  - WRITECMD.LADDRIM loads ADDRB into the internal address register ADDR.
 *  - WRITECMD.ERASEPAGE erases the page containing ADDR (all bytes 0xFF).
 *  - WRITECMD.WRITEONCE programs WDATA at ADDR (NOR: bits can only be
 *    cleared) and then increments ADDR by 4.  Older dfu.c versions also
 *    write ADDRB before each word without LADDRIM; the model flags it if
 *    ADDRB and ADDR ever disagree at a WRITEONCE.
 *  - Both operations need WRITECTRL.WREN and an unlocked MSC, set BUSY for a
 *    few ticks and raise IF.ERASE / IF.WRITE when done.  Addresses outside
 *    the flash set STATUS.INVADDR.
 *  - Time passes at every MSC register access (busy-waiting code advances
 *    it) and between USB requests (sim_step()), where the MSC interrupt
 *    handler of older dfu.c versions runs.
 *
 * Power cuts.  A session (one boot of the bootloader, in its own process)
 * can end after any USB request, or at any flash operation (cut_at_op).  If
 * it ends while a page erase is in progress, the page is left as cut_mode
 * says: erased, unchanged, or partly erased (bits set at random).  A cut at
 * a program operation leaves that word, as cut_mode says, written, still
 * erased, or written with some bits still 1.
 *
 * Oracle.  It does not share the bootloader's view of the download; it
 * follows the requests the host sends (usb_* below):
 *
 *  - A download, from the host's side, starts with a DNLOAD of block 0 and
 *    goes on with blocks 1, 2, ... .  It ends ("boundary") with a session
 *    start (reset), a DNLOAD of block 0 or of a block out of sequence, a
 *    request the device refuses, a GETSTATUS reporting dfuERROR, DFU_ABORT
 *    or DFU_CLRSTATUS.  At a boundary every non-blank application page
 *    becomes STALE: it holds data from before the current download.  A
 *    completed page erase (the page reads blank afterwards) clears it.
 *
 *  I1  No word is programmed while any application page is stale.  (So
 *      before the first byte of a download is programmed, all of pages
 *      8..63 have been erased since the download started.)
 *  I2  Nothing below page 8 is ever erased or programmed.
 *  I3  At every flash operation and at every power cut: if the flash holds
 *      something the bootloader would start (oracle_boot_page(), the
 *      oracle's own version of the boot rules in API.md), the whole
 *      application area equals the original content or a download the host
 *      completed (blocks 0..n-1, then a zero-length DNLOAD the device
 *      accepted), apart from the generation and hash fields of headers.
 *  I4  Only erased words are programmed, apart from the invalidation below.
 *  I5  (from the review) The commit word (STRICT_MAGIC at 0x2094, the marker
 *      at 0x2000) is only programmed after the device accepted a zero-length
 *      DNLOAD of the current download.
 *  I6  No word is programmed with 0xFFFFFFFF, and no word twice between two
 *      erases, apart from the invalidation.
 *
 *  Invalidation: before the first erase of a download, the device programs
 *  0 over 0x2000 and 0x2094 (they hold the commit words of whatever is
 *  installed).  Those writes destroy data, so I1 and I4 allow them; I6
 *  allows them, for these two words only, as the second or third write of
 *  the word since its erase (the third after a power cut during the first
 *  attempt and a retry).  Words present when a test starts count as
 *  written once.
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>

#include "mcu.h"
#include "dfu.h"
#include "toboot-api.h"
#include "sim.h"

#define XXH_NO_LONG_LONG
#define XXH_FORCE_ALIGN_CHECK 0
#define XXH_FORCE_NATIVE_FORMAT 0
#define XXH_PRIVATE_API
#include "xxhash.h"

/* Older dfu.c versions program from an interrupt handler; the current one
 * has none. */
void MSC_Handler(void) __attribute__((weak));
/* All versions of toboot.c have it; the session calls it like
 * bootloader_main() does. */
const struct toboot_configuration *tb_get_config(void);

struct world *W;
uint8_t *sim_flash;

sim_msc_regs_t sim_msc;
sim_cmu_regs_t sim_cmu;

static bool in_session;
static bool nvic_msc;
static uint32_t msc_addr;
static int msc_busy;
static uint32_t msc_pending_if;
static uint32_t ep0_rx_offset;       /* mirrors usb_dev.c */
static uint8_t rx_buffer[64];        /* mirrors usb_dev.c */
static int g_last_status, g_last_timeout;

#define ERASE_TICKS 6
#define WRITE_TICKS 2

static void vrecord(int *count, char msgs[][240], const char *fmt, va_list ap)
{
    if (*count < MAX_MSGS) {
        int n = snprintf(msgs[*count], 240, "[session %d, request %d] ", W->session, W->request);
        vsnprintf(msgs[*count] + n, 240 - n, fmt, ap);
    }
    (*count)++;
}

void violation(const char *fmt, ...)
{
    va_list ap;
    W->vclass[fmt[0] == 'I' && fmt[1] >= '1' && fmt[1] <= '6' ? fmt[1] - '0' : 0]++;
    va_start(ap, fmt);
    vrecord(&W->violations, W->vmsg, fmt, ap);
    va_end(ap);
}

void failure(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vrecord(&W->failures, W->fmsg, fmt, ap);
    va_end(ap);
}

uint32_t xxh32_hdr(const uint8_t *hdr)
{
    return XXH32(hdr, HDR_SIZE - 4, HASH_SEED);
}

static uint32_t rd32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static bool vectors_sane(const uint8_t *p)
{
    uint32_t sp = rd32(p), entry = rd32(p + 4);
    return sp >= RAM_START && sp <= RAM_END && entry >= APP_BASE && entry < FLASH_SIZE;
}

/* Where the bootloader under test puts a download with this block 0
 * (8 or 16), 0 if it refuses it. */
unsigned oracle_block0_page(const uint8_t *b0)
{
    const uint8_t *h = b0 + HDR_OFFSET;
    uint32_t magic = rd32(h), v1 = rd32(b0 + 0x98);
    unsigned start = h[START_OFFSET];
#if APP_MAGIC == STRICT_MAGIC
    unsigned page = 16;
    if (magic == STRICT_MAGIC)
        page = start == 8 ? 8 : 0;
    else if (magic == V2_MAGIC)
        page = start == 16 ? 16 : 0;
    else if ((v1 & 0xffff) == 0x6fb0 && ((v1 >> 16) & 0xff) != 16)
        page = 0;
    /* the reset vector must lie in the program's own part of the flash */
    if (!page || !vectors_sane(b0) || rd32(b0 + 4) < page * PAGE_SIZE)
        return 0;
    return page;
#else
    /* upstream Toboot and toboot-strict.1 (not counting their range checks) */
    if (magic == V2_MAGIC)
        return start;
    if ((v1 & 0xffff) == 0x6fb0)
        return (v1 >> 16) & 0xff;
    return 16;
#endif
}

static bool header_ok(const uint8_t *page, uint32_t magic, unsigned start)
{
    const uint8_t *h = page + HDR_OFFSET;
    return rd32(h) == magic && xxh32_hdr(h) == rd32(h + HASH_OFFSET) && h[START_OFFSET] == start;
}

/* The program the bootloader under test may start.  Current sources (see
 * API.md): page 8 if it holds a toboot-strict header (start 8, correct hash)
 * and sane vectors; page 16 if the first word of page 8 is the page-16
 * marker and page 16 holds a Toboot V2 header (start 16, correct hash), a
 * V1 header naming page 16, or no header, with sane vectors.  Earlier
 * versions: a page-8 Toboot V2 header with start 8 and sane vectors (the
 * tests only download such images to them). */
unsigned oracle_boot_page(void)
{
    const uint8_t *p8 = W->flash + APP_BASE;
#if APP_MAGIC == STRICT_MAGIC
    const uint8_t *p16 = W->flash + 16 * PAGE_SIZE;
    if (rd32(p8) == PAGE16_MARKER) {
        uint32_t magic = rd32(p16 + HDR_OFFSET);
        if (oracle_block0_page(p16) != 16)
            return 0;
        if (magic == V2_MAGIC && !header_ok(p16, V2_MAGIC, 16))
            return 0;
        return 16;
    }
    return header_ok(p8, STRICT_MAGIC, 8) && vectors_sane(p8) ? 8 : 0;
#else
    return header_ok(p8, V2_MAGIC, 8) && vectors_sane(p8) ? 8 : 0;
#endif
}

void world_reset(void)
{
    if (!W) {
        W = mmap(NULL, sizeof(*W), PROT_READ | PROT_WRITE,
                 MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (W == MAP_FAILED) {
            perror("mmap");
            exit(2);
        }
    }
    memset(W, 0, sizeof(*W));
    memset(W->flash, 0xff, sizeof(W->flash));
    W->erasing = -1;
    W->cut_at_op = -1;
    W->cut_at_request = -1;
    W->fail_erase_page = -1;
    sim_flash = W->flash;
}

/* The current flash content is the device's state at the start of the test;
 * its application area counts as bootable content (I3). */
void world_snapshot_original(void)
{
    memcpy(W->original, W->flash, FLASH_SIZE);
    for (unsigned i = 0; i < FLASH_SIZE / 4; i++)
        W->pcount[i] = rd32(W->flash + 4 * i) != 0xffffffffu;
    memcpy(W->good[0], W->flash + APP_BASE, APP_SIZE);
    W->ngood = 1;
}

static uint64_t nonblank_app_pages(void)
{
    uint64_t m = 0;
    for (unsigned p = APP_PAGE; p < NUM_PAGES; p++)
        for (unsigned i = 0; i < PAGE_SIZE; i++)
            if (W->flash[p * PAGE_SIZE + i] != 0xff) {
                m |= 1ull << p;
                break;
            }
    return m;
}

static bool page_blank(unsigned p)
{
    for (unsigned i = 0; i < PAGE_SIZE; i++)
        if (W->flash[p * PAGE_SIZE + i] != 0xff)
            return false;
    return true;
}

/* --- Oracle ---------------------------------------------------------- */

static int zl_ok;   /* a zero-length DNLOAD was accepted since the last boundary */

static void boundary(void)
{
    zl_ok = 0;
    W->erases_since_boundary = 0;
    W->stale |= nonblank_app_pages();
    W->host_active = false;
    W->host_unknown = false;
    W->host_next = 0;
}

/* Application area equals `img`, apart from the gen and hash fields of the
 * headers at pages 8 and 16. */
static bool app_matches(const uint8_t *img)
{
    const uint8_t *f = W->flash + APP_BASE;
    for (unsigned i = 0; i < APP_SIZE; i++) {
        unsigned o = i % PAGE_SIZE;
        if ((i / PAGE_SIZE == 0 || i / PAGE_SIZE == 8) &&
            ((o >= HDR_OFFSET + GEN_OFFSET && o < HDR_OFFSET + GEN_OFFSET + 2) ||
             (o >= HDR_OFFSET + HASH_OFFSET && o < HDR_OFFSET + HDR_SIZE)))
            continue;
        if (f[i] != img[i])
            return false;
    }
    return true;
}

static void oracle_check_boot(const char *when)
{
    if (!oracle_boot_page())
        return;
    for (int k = 0; k < W->ngood; k++)
        if (app_matches(W->good[k]))
            return;
    if (W->complete_unknown)
        return;     /* random test: a download completed from raw packets */
    violation("I3: %s: page %u is bootable, but the application area is neither the original "
              "content nor a download the host completed", when, oracle_boot_page());
}

static void log_op(char kind, unsigned page, uint32_t addr, uint32_t data)
{
    if (W->nops < MAX_OPS) {
        struct flash_op *o = &W->ops[W->nops++];
        o->kind = kind;
        o->page = page;
        o->addr = addr;
        o->data = data;
        o->session = W->session;
        o->request = W->request;
    }
}

/* Called at the start of every USB request: a power cut between requests. */
static int trace = -1;
#define TRACE(...) do { if (trace) fprintf(stderr, __VA_ARGS__); } while (0)

static void request_start(void)
{
    if (trace < 0)
        trace = getenv("TOBOOT_TEST_TRACE") != NULL;
    if (W->cut_at_request >= 0 && W->session_requests >= W->cut_at_request) {
        W->n_cut++;
        fflush(NULL);
        _exit(0);
    }
    W->session_requests++;
    W->request++;
}

static void maybe_cut(void)
{
    if (W->cut_at_op >= 0 && W->nops - 1 == W->cut_at_op) {
        W->n_cut++;
        fflush(NULL);
        _exit(0);
    }
}

static void oracle_erase(unsigned page)
{
    TRACE("   erase %u\n", page);
    log_op('E', page, page * PAGE_SIZE, 0);
    W->n_erase++;
    W->erases_since_boundary++;
    memset(W->pcount + page * PAGE_SIZE / 4, 0, PAGE_SIZE / 4);
    if (page < APP_PAGE)
        violation("I2: erase of bootloader page %u", page);
    memcpy(W->erase_old, W->flash + page * PAGE_SIZE, PAGE_SIZE);
    if ((int)page != W->fail_erase_page)
        memset(W->flash + page * PAGE_SIZE, 0xff, PAGE_SIZE);
    W->erasing = page;
    oracle_check_boot("while erasing");
    maybe_cut();
}

static void oracle_erase_done(void)
{
    if (W->erasing < 0)
        return;
    if (page_blank(W->erasing))
        W->stale &= ~(1ull << W->erasing);
    W->erasing = -1;
}

static void oracle_program(uint32_t addr, uint32_t data)
{
    unsigned page = addr / PAGE_SIZE;
    uint32_t old;
    bool inval = data == 0 && (addr == APP_BASE || addr == APP_BASE + HDR_OFFSET) &&
                 W->erases_since_boundary == 0;
    log_op('P', page, addr, data);
    W->n_program++;
    if (page < APP_PAGE)
        violation("I2: program of bootloader page %u (addr %#x)", page, addr);
    if ((W->stale & APP_MASK) && !inval)
        violation("I1: program at %#x while pages %#llx hold data from before this download",
                  addr, (unsigned long long)W->stale);
    memcpy(&old, W->flash + addr, 4);
    if (old != 0xffffffffu && !inval)
        violation("I4: program of non-erased word at %#x (%#x)", addr, old);
    if (((addr == APP_BASE + HDR_OFFSET && data == STRICT_MAGIC) ||
         (addr == APP_BASE && data == PAGE16_MARKER)) && !zl_ok)
        violation("I5: commit word %#x at %#x written before a zero-length DNLOAD "
                  "completed the download", data, addr);
    if (data == 0xffffffffu)
        violation("I6: program of an all-ones word at %#x", addr);
    if (W->pcount[addr / 4] >= (inval ? 3 : 1))
        violation("I6: word at %#x programmed %d times since its erase", addr,
                  W->pcount[addr / 4] + 1);
    if (W->pcount[addr / 4] < 255)
        W->pcount[addr / 4]++;
    if (W->fail_program_addr && addr == W->fail_program_addr)
        data = 0;
    if (W->cut_at_op >= 0 && W->nops - 1 == W->cut_at_op) {
        /* power cut while this word is programmed */
        if (W->cut_mode == CUT_OLD)
            data = 0xffffffffu;
        else if (W->cut_mode != CUT_ERASED)
            data |= W->cut_program_bits ? W->cut_program_bits
                                        : 0x9e3779b9u * (uint32_t)(W->session + W->nops);
        W->cut_program_value = data;
    }
    if (!(W->fail_stuck_addr && addr == W->fail_stuck_addr)) {
        old &= data;
        memcpy(W->flash + addr, &old, 4);
    }
    oracle_check_boot("after programming");
    maybe_cut();
}

/* --- MSC model -------------------------------------------------------- */

static void msc_exec(uint32_t cmd)
{
    if (cmd & MSC_WRITECMD_LADDRIM) {
        if (msc_busy)
            violation("MSC: LADDRIM while busy");
        msc_addr = sim_msc.ADDRB;
    }
    if (!(cmd & (MSC_WRITECMD_ERASEPAGE | MSC_WRITECMD_WRITEONCE)))
        return;
    sim_msc.STATUS &= ~(MSC_STATUS_INVADDR | MSC_STATUS_LOCKED);
    if (msc_busy) {
        violation("MSC: command %#x while busy", cmd);
        return;
    }
    if (!(sim_msc.WRITECTRL & MSC_WRITECTRL_WREN)) {
        violation("MSC: command %#x without WREN", cmd);
        return;
    }
    if (sim_msc.LOCK != MSC_UNLOCK_CODE) {
        sim_msc.STATUS |= MSC_STATUS_LOCKED;
        return;
    }
    if (msc_addr >= FLASH_SIZE) {
        sim_msc.STATUS |= MSC_STATUS_INVADDR;
        return;
    }
    sim_msc.STATUS |= MSC_STATUS_BUSY;
    if (cmd & MSC_WRITECMD_ERASEPAGE) {
        msc_busy = ERASE_TICKS;
        msc_pending_if |= MSC_IF_ERASE;
        oracle_erase(msc_addr / PAGE_SIZE);
    } else {
        if (msc_addr & 3)
            violation("MSC: unaligned program address %#x", msc_addr);
        if (msc_addr != sim_msc.ADDRB)
            violation("MSC: ADDRB %#x differs from ADDR %#x at WRITEONCE",
                      sim_msc.ADDRB, msc_addr);
        msc_busy = W->fail_busy_forever ? 1 << 30 : WRITE_TICKS;
        msc_pending_if |= MSC_IF_WRITE;
        uint32_t a = msc_addr & ~3u;
        msc_addr += 4;
        oracle_program(a, sim_msc.WDATA);
    }
}

void sim_msc_sync(void)
{
    if (!in_session) {
        fprintf(stderr, "BUG: device code ran outside a session\n");
        abort();
    }
    if (sim_msc.IFC) {
        sim_msc.IF &= ~sim_msc.IFC;
        sim_msc.IFC = 0;
    }
    if (sim_msc.WRITECMD) {
        uint32_t cmd = sim_msc.WRITECMD;
        sim_msc.WRITECMD = 0;
        msc_exec(cmd);
    }
    if (msc_busy && --msc_busy == 0) {
        sim_msc.STATUS &= ~MSC_STATUS_BUSY;
        if (msc_pending_if & MSC_IF_ERASE)
            oracle_erase_done();
        sim_msc.IF |= msc_pending_if;
        msc_pending_if = 0;
    }
}

void sim_nvic_enable(int irq)
{
    if (irq == MSC_IRQn)
        nvic_msc = true;
}

void sim_step(void)
{
    sim_msc_sync();
    if (nvic_msc && MSC_Handler && (sim_msc.IF & sim_msc.IEN))
        MSC_Handler();
}

void sim_steps(int n)
{
    while (n-- > 0)
        sim_step();
}

static bool sim_quiescent(void)
{
    return !msc_busy && !sim_msc.WRITECMD && !sim_msc.IFC &&
           !(nvic_msc && MSC_Handler && (sim_msc.IF & sim_msc.IEN));
}

static void settle(int cap)
{
    sim_step();
    while (!sim_quiescent() && cap-- > 0)
        sim_step();
}

/* --- USB requests, following usb_dev.c ----------------------------------- */

bool usb_dnload(unsigned wValue, const uint8_t *data, unsigned wLength)
{
    bool ok = true, complete = false;
    wValue &= 0xffff;
    wLength &= 0xffff;
    request_start();
    if (wLength == 0) {
        /* usb_setup(): zero-length DNLOAD is handled in the SETUP stage */
        ok = dfu_download(wValue, 0, 0, 0, NULL);
        if (ok)
            zl_ok = 1;
        TRACE("%d: DNLOAD %u len 0 -> %d (state %d)\n", W->request, wValue, ok, dfu_getstate());
        if (ok && W->host_active && W->host_next > 0) {
#if APP_MAGIC == STRICT_MAGIC
            if (W->host_base == 16)    /* the commit word of a page-16 program */
                memcpy(W->host_img, &(uint32_t){ PAGE16_MARKER }, 4);
#endif
            if (W->host_unknown)
                W->complete_unknown = true;
            else if (W->ngood < MAX_GOOD)
                memcpy(W->good[W->ngood++], W->host_img, APP_SIZE);
            W->n_complete++;
        }
        if (!ok)
            boundary();
        sim_step();
        return ok;
    }
    if (wValue == 0)
        boundary();
    /* usb_setup() resets the offset for every DNLOAD with data (since
     * toboot-strict 3.0; it also does when a control read completes).
     * handle_out0(): one call per 64-byte OUT packet. */
    ep0_rx_offset = 0;
    for (unsigned k = 0; k * 64 < wLength; k++) {
        unsigned n = wLength - k * 64 < 64 ? wLength - k * 64 : 64;
        memcpy(rx_buffer, data + k * 64, n);
        uint32_t size = wLength - ep0_rx_offset;
        if (size > 64)
            size = 64;
        if (!dfu_download(wValue, wLength, ep0_rx_offset, size, rx_buffer)) {
            ok = false;
            break;
        }
        ep0_rx_offset += size;
        if (ep0_rx_offset >= wLength) {
            complete = true;
            break;
        }
    }
    TRACE("%d: DNLOAD %u len %u -> %d (state %d)\n", W->request, wValue, wLength, ok, dfu_getstate());
    if (!ok) {
        boundary();
    } else if (complete) {
        W->n_block_ok++;
        if (wValue == 0) {
            memset(W->host_img, 0xff, APP_SIZE);
            uint8_t b0[PAGE_SIZE];
            memset(b0, 0xff, sizeof(b0));
            memcpy(b0, data, wLength > PAGE_SIZE ? PAGE_SIZE : wLength);
            W->host_base = oracle_block0_page(b0);
            TRACE("   oracle: block 0 goes to page %u (magic %#x start %u sp %#x entry %#x v1 %#x)\n",
                  W->host_base, rd32(b0 + HDR_OFFSET), b0[HDR_OFFSET + START_OFFSET], rd32(b0),
                  rd32(b0 + 4), rd32(b0 + 0x98));
        }
        unsigned page = W->host_base + wValue;
        if (wValue == W->host_next && (W->host_active || wValue == 0) && W->host_base >= APP_PAGE &&
            page < NUM_PAGES && ep0_rx_offset == wLength) {
            memcpy(W->host_img + (page - APP_PAGE) * PAGE_SIZE, data,
                   wLength > PAGE_SIZE ? PAGE_SIZE : wLength);
            W->host_active = true;
            W->host_next++;
        } else {
            boundary();
        }
    }
    sim_step();
    return ok;
}

bool raw_dfu_download(unsigned blockNum, unsigned blockLength,
                      unsigned packetOffset, unsigned packetLength,
                      const uint8_t *data)
{
    request_start();
    bool ok = dfu_download(blockNum, blockLength, packetOffset, packetLength, data);
    TRACE("%d: raw %u %u %u %u -> %d (state %d)\n", W->request, blockNum, blockLength,
          packetOffset, packetLength, ok, dfu_getstate());
    if (!ok)
        boundary();
    else
        W->host_unknown = true;
    sim_step();
    return ok;
}

int usb_getstatus(uint8_t *status_out)
{
    uint8_t st[8] = {0};
    request_start();
    dfu_getstatus(st);
    ep0_rx_offset = 0;
    g_last_status = st[0];
    g_last_timeout = st[1] | st[2] << 8 | st[3] << 16;
    if (status_out)
        memcpy(status_out, st, 6);
    TRACE("%d: GETSTATUS -> state %d status %d\n", W->request, st[4], st[0]);
    if (st[4] == dfuERROR)
        boundary();
    sim_step();
    return st[4];
}

int last_status(void)
{
    return g_last_status;
}

int last_poll_timeout(void)
{
    return g_last_timeout;
}

int usb_getstate(void)
{
    request_start();
    int s = dfu_getstate();
    ep0_rx_offset = 0;
    sim_step();
    return s;
}

bool usb_abort(void)
{
    request_start();
    bool ok = dfu_abort();
    TRACE("%d: ABORT -> %d\n", W->request, ok);
    boundary();
    sim_step();
    return ok;
}

bool usb_clrstatus(void)
{
    request_start();
    bool ok = dfu_clrstatus();
    TRACE("%d: CLRSTATUS -> %d\n", W->request, ok);
    boundary();
    sim_step();
    return ok;
}

int poll_until_settled(int max_polls)
{
    int st = dfuIDLE;
    while (max_polls-- > 0) {
        st = usb_getstatus(NULL);
        if (st != dfuDNLOAD_SYNC && st != dfuDNBUSY)
            return st;
        settle(64);
    }
    return st;
}

/* What dfu-util -D does: blocks of wTransferSize, GETSTATUS until
 * dfuDNLOAD_IDLE after each, a zero-length DNLOAD, then GETSTATUS until the
 * device is in dfuMANIFEST_WAIT_RESET. */
int dfu_util_download(const uint8_t *img, size_t len)
{
    unsigned block = 0;
    for (size_t off = 0; off < len; off += DFU_TRANSFER_SIZE, block++) {
        unsigned n = len - off < DFU_TRANSFER_SIZE ? len - off : DFU_TRANSFER_SIZE;
        if (!usb_dnload(block, img + off, n))
            return usb_getstatus(NULL);
        int st = poll_until_settled(100000);
        if (st != dfuDNLOAD_IDLE)
            return st;
    }
    if (!usb_dnload(block, NULL, 0))
        return usb_getstatus(NULL);
    int st = usb_getstatus(NULL);     /* MANIFEST_SYNC -> MANIFEST */
    if (st == dfuMANIFEST)
        st = usb_getstatus(NULL);     /* MANIFEST -> MANIFEST_WAIT_RESET */
    settle(100000);
    return st;
}

/* --- Sessions --------------------------------------------------------- */

static void on_alarm(int sig)
{
    (void)sig;
    static const char m[] = "session timed out\n";
    if (write(2, m, sizeof(m) - 1) < 0) { /* nothing to do */ }
    _exit(3);
}

void session(void (*fn)(void *), void *arg)
{
    fflush(NULL);
    W->session++;
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        exit(2);
    }
    if (pid == 0) {
        signal(SIGALRM, on_alarm);
        alarm(120);
        in_session = true;
        memset(&sim_msc, 0, sizeof(sim_msc));
        sim_cmu.STATUS = CMU_STATUS_AUXHFRCORDY;
        W->session_requests = 0;
        boundary();           /* a reset ends any download */
        oracle_check_boot("at session start");
        /* What bootloader_main() and updater() do before USB is serviced. */
        tb_get_config();
        dfu_init();
        fn(arg);
        fflush(NULL);
        _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
    /* A session that ended during a page erase is a power cut in mid-erase. */
    if (W->erasing >= 0) {
        uint8_t *p = W->flash + W->erasing * PAGE_SIZE;
        if (W->cut_mode == CUT_OLD) {
            memcpy(p, W->erase_old, PAGE_SIZE);
        } else if (W->cut_mode == CUT_PARTIAL) {
            uint32_t x = 0x9e3779b9u * (uint32_t)(W->session + W->nops);
            for (unsigned i = 0; i < PAGE_SIZE; i++) {
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                p[i] = W->erase_old[i] | (uint8_t)x;
            }
        } else if (W->cut_mode == CUT_BITS) {
            uint64_t x = 0x9e3779b97f4a7c15ull ^ (uint64_t)(W->session * 7919 + W->nops);
            uint64_t thr = (uint64_t)(W->cut_q * 18446744073709551615.0);
            for (unsigned i = 0; i < PAGE_SIZE; i++) {
                uint8_t b = W->erase_old[i];
                for (int k = 0; k < 8; k++) {
                    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                    if (x < thr)
                        b |= 1u << k;
                }
                p[i] = b;
            }
        }
        W->erasing = -1;
        in_session = true;     /* the oracle only reads */
        oracle_check_boot("after a power cut during an erase");
        in_session = false;
    }
    if (WIFSIGNALED(status) || WEXITSTATUS(status) != 0) {
        W->crashes++;
        failure("session process died (%s %d) - see sanitizer output above",
                WIFSIGNALED(status) ? "signal" : "exit status",
                WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    }
    W->cut_at_op = -1;
    W->cut_at_request = -1;
}
