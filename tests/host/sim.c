/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Simulated EFM32HG flash controller (MSC) and flash, plus the oracle that
 * checks every erase and program against the security invariants.
 *
 * Model of the MSC, as far as toboot/dfu.c relies on it:
 *  - WRITECMD.LADDRIM loads ADDRB into the internal address register ADDR.
 *  - WRITECMD.ERASEPAGE erases the page containing ADDR (all bytes 0xFF).
 *  - WRITECMD.WRITEONCE programs WDATA at ADDR (NOR: bits can only be
 *    cleared) and then increments ADDR by 4.  dfu.c also writes ADDRB before
 *    each word without LADDRIM; the model flags it if ADDRB and ADDR ever
 *    disagree, since that would make the result depend on which of the two
 *    the hardware uses.
 *  - Both operations need WRITECTRL.WREN and an unlocked MSC, set BUSY for a
 *    few ticks and raise IF.ERASE / IF.WRITE when done.  Addresses outside
 *    the flash set STATUS.INVADDR.
 *  - The MSC interrupt handler runs between "USB requests" (sim_step()), as
 *    on the device, where both interrupts have the same priority.
 * An erase takes effect when it is issued; a power cut during an erase is
 * modelled as happening after it.
 *
 * Oracle.  It states the security property directly and does not share the
 * bootloader's idea of which header is "the installed one":
 *
 *  A page is PROTECTED if, when a bootloader session starts, it holds data
 *  (is not blank) and some valid V2 header on a page >= FIRST_FREE_PAGE
 *  names it in its erase mask (any header: genuine, old, or planted by an
 *  attacker in application data).  It stays protected, across sessions,
 *  until an erase of it has completed.
 *
 *  P1  No word is programmed while any page is protected.
 *  A protected page is ANCHORED if one of those headers lies at the same or
 *  a lower page.  An application's header is at its start page, below its
 *  code and data, so everything an application's mask names above it is
 *  anchored; pages named only by headers above them are typically pages an
 *  attacker "protected" with a planted header.
 *
 *  P2  At every point (any of which can be a power cut), every anchored
 *      protected page is named by a header that is valid at that moment, so
 *      the next download erases it again.  A page whose erase is in
 *      progress counts as protected and its own header as already
 *      destroyed.  Exemption (residual R2): a page holding a header that
 *      names itself and is named by no other header, while it is itself
 *      being erased.  Protected pages that are not anchored and lose every
 *      naming header by a power cut are counted as residual R3; both
 *      residuals are documented in the README.
 *  P3  Nothing below FIRST_FREE_PAGE (Toboot) is ever erased or programmed.
 *  P4  Only erased words are programmed, and only into the page that was
 *      erased last.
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
#include "toboot-internal.h"
#include "sim.h"

#define XXH_NO_LONG_LONG
#define XXH_FORCE_ALIGN_CHECK 0
#define XXH_FORCE_NATIVE_FORMAT 0
#define XXH_PRIVATE_API
#include "xxhash.h"

void MSC_Handler(void);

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

#define ERASE_TICKS 4
#define WRITE_TICKS 2

static void vrecord(int *count, char msgs[][200], const char *fmt, va_list ap)
{
    if (*count < MAX_MSGS) {
        int n = snprintf(msgs[*count], 200, "[session %d] ", W->session);
        vsnprintf(msgs[*count] + n, 200 - n, fmt, ap);
    }
    (*count)++;
}

void violation(const char *fmt, ...)
{
    va_list ap;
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
    return XXH32(hdr, sizeof(struct toboot_configuration) - 4, HASH_SEED);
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
    W->last_erased = -1;
    W->erasing = -1;
    sim_flash = W->flash;
}

void world_snapshot_original(void)
{
    memcpy(W->original, W->flash, FLASH_SIZE);
}

bool header_valid_at(unsigned page)
{
    const uint8_t *h = W->flash + page * PAGE_SIZE + HDR_OFFSET;
    struct toboot_configuration c;
    memcpy(&c, h, sizeof(c));
    return c.magic == V2_MAGIC && xxh32_hdr(h) == c.reserved_hash;
}

/* Union of the erase masks of all valid headers on pages >= FIRST_FREE_PAGE
 * (except the one on except_page), without Toboot's pages. */
uint64_t oracle_named(int except_page)
{
    uint64_t m = 0;
    for (unsigned p = FIRST_FREE_PAGE; p < NUM_PAGES; p++) {
        if ((int)p == except_page || !header_valid_at(p))
            continue;
        struct toboot_configuration c;
        memcpy(&c, W->flash + p * PAGE_SIZE + HDR_OFFSET, sizeof(c));
        m |= ((uint64_t)c.erase_mask_hi << 32) | c.erase_mask_lo;
    }
    return m & ~((1ull << FIRST_FREE_PAGE) - 1);
}

static uint64_t nonblank_pages(void)
{
    uint64_t m = 0;
    for (unsigned p = 0; p < NUM_PAGES; p++)
        for (unsigned i = 0; i < PAGE_SIZE; i++)
            if (W->flash[p * PAGE_SIZE + i] != 0xff) {
                m |= 1ull << p;
                break;
            }
    return m;
}

/* Pages named by a valid header (>= FIRST_FREE_PAGE) at the same or a lower page */
static uint64_t oracle_anchored_named(void)
{
    uint64_t m = 0;
    for (unsigned p = FIRST_FREE_PAGE; p < NUM_PAGES; p++) {
        if (!header_valid_at(p))
            continue;
        struct toboot_configuration c;
        memcpy(&c, W->flash + p * PAGE_SIZE + HDR_OFFSET, sizeof(c));
        m |= (((uint64_t)c.erase_mask_hi << 32) | c.erase_mask_lo) & ~((1ull << p) - 1);
    }
    return m;
}

static void oracle_check_p2(const char *when, unsigned page)
{
    uint64_t prot = W->secrets & W->anchored;
    if (W->erasing >= 0 && W->erasing_exempt)
        prot &= ~(1ull << W->erasing);
    uint64_t lost = prot & ~oracle_named(-1);
    if (lost)
        violation("P2: %s page %u, protected pages %#llx are named by no valid header "
                  "(a power cut now would let them survive the next download)",
                  when, page, (unsigned long long)lost);
}

/* Independent re-implementation of the header selection in tb_get_config():
 * the valid V2 header with the highest generation (first one on ties), pages
 * 1..63.  Returns its erase mask without Toboot's pages, 0 if none. */
uint64_t oracle_selected_mask(int *page_out)
{
    uint32_t best = 0;
    int best_page = -1;
    for (unsigned p = 1; p < NUM_PAGES; p++) {
        const uint8_t *h = W->flash + p * PAGE_SIZE + HDR_OFFSET;
        struct toboot_configuration c;
        memcpy(&c, h, sizeof(c));
        if (c.magic != V2_MAGIC || xxh32_hdr(h) != c.reserved_hash)
            continue;
        if (c.reserved_gen > best) {
            best = c.reserved_gen;
            best_page = p;
        }
    }
    if (page_out)
        *page_out = best_page;
    if (best_page < 0)
        return 0;
    struct toboot_configuration c;
    memcpy(&c, W->flash + best_page * PAGE_SIZE + HDR_OFFSET, sizeof(c));
    uint64_t m = ((uint64_t)c.erase_mask_hi << 32) | c.erase_mask_lo;
    return m & ~((1ull << FIRST_FREE_PAGE) - 1);
}

static void log_op(char kind, unsigned page, uint32_t addr)
{
    if (W->nops < MAX_OPS) {
        struct flash_op *o = &W->ops[W->nops++];
        o->kind = kind;
        o->page = page;
        o->addr = addr;
        o->session = W->session;
    }
}

static void oracle_erase(unsigned page)
{
    uint64_t bit = 1ull << page;
    log_op('E', page, page * PAGE_SIZE);
    W->n_erase++;
    if (page < FIRST_FREE_PAGE)
        violation("P3: erase of Toboot page %u", page);
    bool self_only = false;
    if (header_valid_at(page)) {
        struct toboot_configuration c;
        memcpy(&c, W->flash + page * PAGE_SIZE + HDR_OFFSET, sizeof(c));
        uint64_t own = ((uint64_t)c.erase_mask_hi << 32) | c.erase_mask_lo;
        self_only = (own & bit) && !(oracle_named(page) & bit);
    }
    memset(W->flash + page * PAGE_SIZE, 0xff, PAGE_SIZE);
    W->erasing = page;
    W->erasing_exempt = self_only;
    W->last_erased = page;
    oracle_check_p2("while erasing", page);
}

static void oracle_erase_done(void)
{
    if (W->erasing < 0)
        return;
    W->secrets &= ~(1ull << W->erasing);
    W->anchored &= ~(1ull << W->erasing);
    W->initial_prot &= ~(1ull << W->erasing);
    unsigned page = W->erasing;
    W->erasing = -1;
    oracle_check_p2("after erasing", page);
}

static void oracle_program(uint32_t addr, uint32_t data)
{
    unsigned page = addr / PAGE_SIZE;
    uint32_t old;
    log_op('P', page, addr);
    W->n_program++;
    if (page < FIRST_FREE_PAGE)
        violation("P3: program of Toboot page %u (addr %#x)", page, addr);
    if (W->secrets)
        violation("P1: program at %#x while protected pages %#llx still hold data",
                  addr, (unsigned long long)W->secrets);
    if ((int)page != W->last_erased || W->erasing >= 0)
        violation("P4: program at %#x (page %u), but the last erase was page %d%s",
                  addr, page, W->last_erased, W->erasing >= 0 ? " and is not done" : "");
    memcpy(&old, W->flash + addr, 4);
    if (old != 0xffffffffu)
        violation("P4: program of non-erased word at %#x (%#x)", addr, old);
    old &= data;
    memcpy(W->flash + addr, &old, 4);
}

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
    if (cmd & MSC_WRITECMD_ERASEPAGE) {
        oracle_erase(msc_addr / PAGE_SIZE);
        msc_busy = ERASE_TICKS;
        msc_pending_if |= MSC_IF_ERASE;
    } else {
        if (msc_addr & 3)
            violation("MSC: unaligned program address %#x", msc_addr);
        if (msc_addr != sim_msc.ADDRB)
            violation("MSC: ADDRB %#x differs from ADDR %#x at WRITEONCE",
                      sim_msc.ADDRB, msc_addr);
        oracle_program(msc_addr & ~3u, sim_msc.WDATA);
        msc_addr += 4;
        msc_busy = WRITE_TICKS;
        msc_pending_if |= MSC_IF_WRITE;
    }
    sim_msc.STATUS |= MSC_STATUS_BUSY;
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
    if (nvic_msc && (sim_msc.IF & sim_msc.IEN))
        MSC_Handler();
}

void sim_steps(int n)
{
    while (n-- > 0)
        sim_step();
}

bool sim_quiescent(void)
{
    return !msc_busy && !sim_msc.WRITECMD && !sim_msc.IFC &&
           !(nvic_msc && (sim_msc.IF & sim_msc.IEN));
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
    bool ok = true;
    wValue &= 0xffff;
    wLength &= 0xffff;
    if (wLength == 0) {
        /* usb_setup(): zero-length DNLOAD is handled in the SETUP stage */
        ok = dfu_download(wValue, 0, 0, 0, NULL);
        W->n_manifest += ok;
        sim_step();
        return ok;
    }
    /* handle_out0(): one call per 64-byte OUT packet; ep0_rx_offset is only
     * reset when a control read completes, exactly as in usb_dev.c. */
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
            W->n_block_ok++;
            break;
        }
    }
    sim_step();
    return ok;
}

bool raw_dfu_download(unsigned blockNum, unsigned blockLength,
                      unsigned packetOffset, unsigned packetLength,
                      const uint8_t *data)
{
    bool ok = dfu_download(blockNum, blockLength, packetOffset, packetLength, data);
    sim_step();
    return ok;
}

int usb_getstatus(uint8_t *status_out)
{
    uint8_t st[8] = {0};
    dfu_getstatus(st);
    ep0_rx_offset = 0;
    if (status_out)
        memcpy(status_out, st, 6);
    sim_step();
    return st[4];
}

int usb_getstate(void)
{
    int s = dfu_getstate();
    ep0_rx_offset = 0;
    sim_step();
    return s;
}

bool usb_abort(void)
{
    bool ok = dfu_abort();
    sim_step();
    return ok;
}

bool usb_clrstatus(void)
{
    bool ok = dfu_clrstatus();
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

int dfu_util_download(const uint8_t *img, size_t len)
{
    unsigned block = 0;
    for (size_t off = 0; off < len; off += DFU_TRANSFER_SIZE, block++) {
        unsigned n = len - off < DFU_TRANSFER_SIZE ? len - off : DFU_TRANSFER_SIZE;
        if (!usb_dnload(block, img + off, n))
            return usb_getstatus(NULL);
        int st = poll_until_settled(10000);
        if (st != dfuDNLOAD_IDLE)
            return st;
    }
    if (!usb_dnload(block, NULL, 0))
        return usb_getstatus(NULL);
    usb_getstatus(NULL);              /* MANIFEST_SYNC -> MANIFEST */
    int st = usb_getstatus(NULL);     /* MANIFEST -> MANIFEST_WAIT_RESET */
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
        alarm(60);
        in_session = true;
        memset(&sim_msc, 0, sizeof(sim_msc));
        sim_cmu.STATUS = CMU_STATUS_AUXHFRCORDY;
        /* Protected pages a power cut left without any naming header:
         * a residual if they were not anchored (P2 has already reported
         * them otherwise). */
        uint64_t named = oracle_named(-1);
        uint64_t orphans = W->secrets & ~named & ~W->anchored;
        W->residual |= orphans;
        W->secrets &= ~orphans;
        /* Pages protected by any valid header when the bootloader starts */
        uint64_t fresh = named & nonblank_pages() & ~W->residual;
        W->anchored |= oracle_anchored_named() & fresh;
        W->secrets |= fresh;
        if (W->session == 1)
            W->initial_prot = W->secrets;
        W->last_erased = -1;
        oracle_check_p2("at session start, before", 0);
        /* What bootloader_main() and updater() do before USB is serviced. */
        tb_get_config();
        dfu_init();
        if (tb_first_free_sector() != FIRST_FREE_PAGE)
            failure("tb_first_free_sector() = %u, expected %u",
                    tb_first_free_sector(), FIRST_FREE_PAGE);
        fn(arg);
        fflush(NULL);
        _exit(0);
    }
    int status;
    waitpid(pid, &status, 0);
    /* A session that ended during an erase is a power cut in mid-erase: the
     * page stays protected unless it is the documented residual case. */
    if (W->erasing >= 0) {
        W->initial_prot &= ~(1ull << W->erasing);   /* now partly erased */
        if (W->erasing_exempt) {
            W->residual |= 1ull << W->erasing;
            W->secrets &= ~(1ull << W->erasing);
        }
        W->erasing = -1;
    }
    if (WIFSIGNALED(status) || WEXITSTATUS(status) != 0) {
        W->crashes++;
        failure("session process died (%s %d) - see sanitizer output above",
                WIFSIGNALED(status) ? "signal" : "exit status",
                WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    }
}
