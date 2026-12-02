/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Host-side unit tests for toboot/dfu.c (with toboot/toboot.c), driven
 * through the same entry points that usb_dev.c uses.  See sim.c for the
 * flash model and the invariants (P1..P5) checked on every flash operation.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dfu.h"
#include "toboot-api.h"
#include "sim.h"

_Static_assert(HASH_OFFSET == offsetof(struct toboot_configuration, reserved_hash), "header layout");

/* ---------------------------------------------------------------------- */
/* Deterministic PRNG                                                       */

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;

static uint64_t rnd(void)
{
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return rng_state = x;
}

static unsigned rnd_below(unsigned n)
{
    return n ? (unsigned)(rnd() % n) : 0;
}

static void rnd_fill(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        p[i] = (uint8_t)rnd();
}

/* ---------------------------------------------------------------------- */
/* Images                                                                   */

enum img_type { IMG_V2, IMG_V1, IMG_LEGACY };

struct image {
    enum img_type type;
    unsigned start;          /* page the image is placed at */
    size_t len;
    uint8_t data[FLASH_SIZE];
};

static void put32(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4);
}

static uint32_t get32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static void set_v2_header(uint8_t *img, unsigned start, uint64_t mask,
                          uint16_t gen, uint8_t config, bool sign)
{
    struct toboot_configuration c;
    memset(&c, 0, sizeof(c));
    c.magic = V2_MAGIC;
    c.reserved_gen = gen;
    c.start = (uint8_t)start;
    c.config = config;
    c.lock_entry = 0;
    c.erase_mask_lo = (uint32_t)mask;
    c.erase_mask_hi = (uint32_t)(mask >> 32);
    memcpy(img + HDR_OFFSET, &c, sizeof(c));
    if (sign)
        put32(img + HDR_OFFSET + HASH_OFFSET, xxh32_hdr(img + HDR_OFFSET));
}

/* start is a page number for V2 and V1; legacy images always go to page 16 */
static void make_image(struct image *im, enum img_type type, unsigned start,
                       size_t len, uint64_t mask)
{
    memset(im, 0, sizeof(*im));
    im->type = type;
    im->len = len;
    rnd_fill(im->data, len);
    if (len < HDR_OFFSET + sizeof(struct toboot_configuration))
        return;
    if (type == IMG_V2) {
        /* config has the FAKE flag set on purpose: Toboot must clear it */
        set_v2_header(im->data, start, mask, 0,
                      TOBOOT_CONFIG_FLAG_AUTORUN | TOBOOT_CONFIG_FAKE, false);
        im->start = start;
    } else if (type == IMG_V1) {
        put32(im->data + 0x94, 0);
        put32(im->data + 0x98, 0x6fb0u | ((uint32_t)(start & 0xff) << 16));
        im->start = start;
    } else {
        put32(im->data + 0x94, 0);
        put32(im->data + 0x98, 0);
        im->start = 16;
    }
}

/* Place an already-installed V2 application directly into flash. */
static void install_v2(unsigned start, unsigned npages, uint64_t mask, uint16_t gen)
{
    uint8_t *p = W->flash + start * PAGE_SIZE;
    rnd_fill(p, npages * PAGE_SIZE);
    set_v2_header(p, start, mask, gen, TOBOOT_CONFIG_FLAG_AUTORUN, true);
}

static void fill_page(unsigned page, uint8_t tag)
{
    uint8_t *p = W->flash + page * PAGE_SIZE;
    for (unsigned i = 0; i < PAGE_SIZE; i++)
        p[i] = (uint8_t)(tag ^ (i * 7) ^ (page << 3));
}

/* Standard device: Toboot in pages 0..5, an application at app_start with
 * erase mask `mask`, secret data in every mask page outside the app. */
static void setup_device(unsigned app_start, unsigned app_pages, uint64_t mask, uint16_t gen)
{
    world_reset();
    for (unsigned p = 0; p < FIRST_FREE_PAGE; p++)
        fill_page(p, 0xA5);
    install_v2(app_start, app_pages, mask, gen);
    mask &= ~((1ull << FIRST_FREE_PAGE) - 1);
    for (unsigned p = FIRST_FREE_PAGE; p < NUM_PAGES; p++)
        if ((mask >> p & 1) && (p < app_start || p >= app_start + app_pages))
            fill_page(p, 0x5E);
    world_snapshot_original();
}

/* A valid V2 header written into application data at page `page`, as an
 * attacker could make an application store it (e.g. as part of a user name
 * kept in flash).  The page keeps its other contents. */
static void plant_header(unsigned page, uint16_t gen, uint64_t mask)
{
    set_v2_header(W->flash + page * PAGE_SIZE, 16, mask, gen,
                  TOBOOT_CONFIG_FLAG_AUTORUN | TOBOOT_CONFIG_FLAG_ENABLE_IRQ, true);
}

/* ---------------------------------------------------------------------- */
/* Checks                                                                   */

static bool page_is(unsigned page, uint8_t v)
{
    for (unsigned i = 0; i < PAGE_SIZE; i++)
        if (W->flash[page * PAGE_SIZE + i] != v)
            return false;
    return true;
}

static bool page_original(unsigned page)
{
    return !memcmp(W->flash + page * PAGE_SIZE, W->original + page * PAGE_SIZE, PAGE_SIZE);
}

static void check_toboot_untouched(void)
{
    for (unsigned p = 0; p < FIRST_FREE_PAGE; p++)
        CHECK(page_original(p), "Toboot page %u was modified", p);
}

/* Every page of `mask` is either fully erased or exactly as before. */
static void check_erased_or_untouched(uint64_t mask)
{
    for (unsigned p = FIRST_FREE_PAGE; p < NUM_PAGES; p++)
        if (mask >> p & 1)
            CHECK(page_is(p, 0xff) || page_original(p),
                  "secret page %u is neither erased nor untouched", p);
}

static void check_no_flash_ops(void)
{
    CHECK(W->nops == 0, "expected no flash operation, saw %d (first: %c page %u)",
          W->nops, W->nops ? W->ops[0].kind : '-', W->nops ? W->ops[0].page : 0);
}

/* The image was written at its start page; V2 headers carry gen/hash. */
static void check_image(const struct image *im, uint16_t expect_gen)
{
    uint8_t want[FLASH_SIZE];
    size_t len = im->len;
    memcpy(want, im->data, len);
    if (im->type == IMG_V2) {
        struct toboot_configuration c;
        memcpy(&c, want + HDR_OFFSET, sizeof(c));
        c.reserved_gen = expect_gen;
        c.config &= ~TOBOOT_CONFIG_FAKE;
        memcpy(want + HDR_OFFSET, &c, sizeof(c));
        put32(want + HDR_OFFSET + HASH_OFFSET, xxh32_hdr(want + HDR_OFFSET));
    }
    const uint8_t *got = W->flash + im->start * PAGE_SIZE;
    size_t bad = len;
    for (size_t i = 0; i < len; i++)
        if (got[i] != want[i]) {
            bad = i;
            break;
        }
    CHECK(bad == len, "image content differs at offset %zu (got %02x want %02x)",
          bad, bad < len ? got[bad] : 0, bad < len ? want[bad] : 0);
    /* the rest of the last page stays erased */
    for (size_t i = len; i % PAGE_SIZE; i++)
        if (got[i] != 0xff) {
            CHECK(0, "byte after image end at offset %zu is %02x, not erased", i, got[i]);
            break;
        }
}

/* Index of the first program operation in a session, or W->nops. */
static int first_program(int session)
{
    for (int i = 0; i < W->nops; i++)
        if (W->ops[i].session == session && W->ops[i].kind == 'P')
            return i;
    return W->nops;
}

/* All pages of `mask` were erased in `session` after op index `from` and
 * before the first program after `from`. */
static void check_mask_erased_before_program(uint64_t mask, int session, int from)
{
    uint64_t seen = 0;
    for (int i = from; i < W->nops; i++) {
        if (W->ops[i].session != session)
            continue;
        if (W->ops[i].kind == 'P')
            break;
        seen |= 1ull << W->ops[i].page;
    }
    CHECK((mask & ~seen) == 0, "mask pages %#llx not erased before the first program",
          (unsigned long long)(mask & ~seen));
}

static int erase_index(int session, unsigned page, int from)
{
    for (int i = from; i < W->nops; i++)
        if (W->ops[i].session == session && W->ops[i].kind == 'E' && W->ops[i].page == page)
            return i;
    return -1;
}

/* ---------------------------------------------------------------------- */
/* Test runner                                                              */

static int tests_run, tests_failed;

static void report(const char *name, bool expect_violations_free)
{
    bool bad = W->failures || W->crashes || (expect_violations_free && W->violations);
    tests_run++;
    if (bad)
        tests_failed++;
    printf("%s %s", bad ? "FAIL" : "ok  ", name);
    if (W->violations || W->failures)
        printf("  (%d invariant violations, %d check failures)", W->violations, W->failures);
    printf("\n");
    if (bad) {
        for (int i = 0; i < W->violations && i < MAX_MSGS; i++)
            printf("      violation: %s\n", W->vmsg[i]);
        for (int i = 0; i < W->failures && i < MAX_MSGS; i++)
            printf("      check:     %s\n", W->fmsg[i]);
    }
}

#define FULL_MASK_TEST (1ull << 31 | 1ull << 32 | 1ull << 40 | 1ull << 63 | 0x3full)

/* ---------------------------------------------------------------------- */
/* Normal downloads                                                         */

static struct image IMG;   /* the image a session downloads */
static int g_state;        /* final DFU state of a session */
static int g_n;            /* scratch parameter */

static void s_dfu_util(void *arg)
{
    (void)arg;
    g_state = dfu_util_download(IMG.data, IMG.len);
    CHECK(g_state == dfuMANIFEST_WAIT_RESET, "download ended in state %d", g_state);
}

static void s_dfu_util_any(void *arg)
{
    (void)arg;
    W->out_state = dfu_util_download(IMG.data, IMG.len);
}

static void test_normal_v2(void)
{
    /* mask covers pages 31/32 (lo/hi boundary), 40, 63 and Toboot pages 0..5 */
    setup_device(16, 2, FULL_MASK_TEST, 7);
    fill_page(50, 0x33);           /* unrelated data, not in the mask */
    world_snapshot_original();
    make_image(&IMG, IMG_V2, 16, 3 * 1024 + 512, 1ull << 45);
    session(s_dfu_util, NULL);
    check_toboot_untouched();
    CHECK(page_is(31, 0xff) && page_is(32, 0xff) && page_is(40, 0xff) && page_is(63, 0xff),
          "mask pages not erased");
    CHECK(page_original(50), "page outside mask and image was modified");
    check_image(&IMG, 8);
    check_mask_erased_before_program(FULL_MASK_TEST & ~0x3full, 1, 0);
    int hp;
    oracle_selected_mask(&hp);
    CHECK(hp == 16, "new header not selected (page %d)", hp);
    report("normal V2 download over app with erase mask (pages 31,32,40,63)", true);
}

static void test_normal_v1(void)
{
    uint64_t mask = 1ull << 40 | 1ull << 41;
    setup_device(16, 2, mask, 3);
    install_v2(30, 1, 0, 2);       /* an older, unrelated V2 image */
    world_snapshot_original();
    make_image(&IMG, IMG_V1, 20, 2 * 1024 + 100, 0);
    session(s_dfu_util, NULL);
    check_toboot_untouched();
    check_image(&IMG, 0);
    CHECK(page_is(40, 0xff) && page_is(41, 0xff), "mask pages not erased");
    CHECK(page_is(16, 0xff) && page_is(30, 0xff), "old V2 header pages not erased");
    check_mask_erased_before_program(mask | 1ull << 16 | 1ull << 30, 1, 0);
    int e16 = erase_index(1, 16, 0), e30 = erase_index(1, 30, 0),
        e40 = erase_index(1, 40, 0), e41 = erase_index(1, 41, 0);
    CHECK(e16 > e30 && e16 > e40 && e16 > e41,
          "installed header page 16 was not the last page cleared");
    report("normal V1 download (erases mask and all V2 headers, header page last)", true);
}

static void test_normal_legacy(void)
{
    uint64_t mask = 1ull << 60 | 1ull << 61;
    setup_device(20, 2, mask, 1);
    make_image(&IMG, IMG_LEGACY, 0, 4096, 0);
    session(s_dfu_util, NULL);
    check_toboot_untouched();
    check_image(&IMG, 0);
    CHECK(page_is(60, 0xff) && page_is(61, 0xff), "mask pages not erased");
    check_mask_erased_before_program(mask | 1ull << 20, 1, 0);
    report("normal legacy download (to page 16)", true);
}

static void test_unaligned_lengths(void)
{
    static const size_t lens[] = {1023, 1025, 2050, 3073, 3074, 3075, 4096 + 3};
    for (unsigned i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
        setup_device(16, 1, 1ull << 50, 1);
        make_image(&IMG, IMG_V2, 18, lens[i], 0);
        session(s_dfu_util, NULL);
        check_toboot_untouched();
        check_image(&IMG, 2);
        if (W->failures || W->violations)
            break;
    }
    report("image lengths not a multiple of 4 (incl. last block of 1..3 bytes)", true);
}

static void test_booster_image(void)
{
    const char *extra = getenv("TOBOOT_BOOSTED_BIN");
    const char *paths[] = {extra ? extra : ""};
    int done = 0;
    for (unsigned i = 0; i < 1; i++) {
        if (!paths[i][0])
            continue;
        FILE *f = fopen(paths[i], "rb");
        if (!f) {
            failure("cannot open %s", paths[i]);
            continue;
        }
        setup_device(16, 4, 1ull << 62 | 1ull << 63, 5);
        memset(&IMG, 0, sizeof(IMG));
        IMG.len = fread(IMG.data, 1, sizeof(IMG.data), f);
        fclose(f);
        IMG.type = IMG_V2;
        IMG.start = 16;
        CHECK(get32(IMG.data + HDR_OFFSET) == V2_MAGIC, "%s has no V2 header", paths[i]);
        session(s_dfu_util, NULL);
        check_toboot_untouched();
        check_image(&IMG, 6);
        CHECK(page_is(62, 0xff) && page_is(63, 0xff), "mask pages not erased");
        printf("      (booster image %s, %zu bytes)\n", paths[i], IMG.len);
        done++;
    }
    if (!done) {
        printf("skip booster (Toboot updater) image: none built yet (run make release)\n");
        return;
    }
    report("booster (Toboot updater) image downloads like any application", true);
}

static void test_erase_all_mask_order(void)
{
    setup_device(16, 2, ~0ull, 9);
    make_image(&IMG, IMG_V2, 20, 2048, 0);
    session(s_dfu_util, NULL);
    check_toboot_untouched();
    check_image(&IMG, 10);
    /* expected: 6..63 without 16 ascending, then 16, then image pages */
    int i = 0;
    for (unsigned p = FIRST_FREE_PAGE; p < NUM_PAGES; p++) {
        if (p == 16)
            continue;
        CHECK(W->ops[i].kind == 'E' && W->ops[i].page == p,
              "erase #%d was %c page %u, expected page %u", i, W->ops[i].kind, W->ops[i].page, p);
        i++;
    }
    CHECK(W->ops[i].kind == 'E' && W->ops[i].page == 16, "header page 16 not cleared last");
    CHECK(W->ops[i + 1].kind == 'E' && W->ops[i + 1].page == 20, "image page 20 not erased next");
    report("erase-everything mask: all pages cleared, installed header page last", true);
}

/* ---------------------------------------------------------------------- */
/* Interrupted clearing (power cut at every step)                           */

static void s_block0_then_polls(void *arg)
{
    (void)arg;
    if (!usb_dnload(0, IMG.data, 1024))
        return;
    for (int i = 0; i < g_n; i++) {
        if (i)
            sim_steps(8);
        usb_getstatus(NULL);
    }
    /* power cut here, usually while the erase the last poll started runs */
}

static struct image ATTACK;

static void s_attacker_download(void *arg)
{
    (void)arg;
    dfu_util_download(ATTACK.data, ATTACK.len);
}

static int g_residual_cuts;

static void interrupted_clearing(uint64_t mask, enum img_type first)
{
    g_residual_cuts = 0;
    for (g_n = 0; g_n < 70; g_n++) {
        setup_device(16, 2, mask, 4);
        make_image(&IMG, first, 16, 2048, 0);
        make_image(&ATTACK, IMG_V2, 24, 1024, 0);
        session(s_block0_then_polls, NULL);
        check_toboot_untouched();
        session(s_attacker_download, NULL);
        check_toboot_untouched();
        CHECK(W->secrets == 0, "after power cut at poll %d, secret pages %#llx survived "
              "into an attacker's image", g_n, (unsigned long long)W->secrets);
        if (W->residual)
            g_residual_cuts++;
        if (W->failures || W->violations)
            break;
    }
}

static void test_interrupted_clearing_erase_all(void)
{
    interrupted_clearing(~0ull, IMG_V2);
    printf("      (%d of 70 cut points hit residual R2: the app's own first page, "
           "named only by its own header, cut during its own erase)\n", g_residual_cuts);
    report("power cut at every step of an erase-everything clear, then attacker download", true);
}

static void test_interrupted_clearing_legacy(void)
{
    interrupted_clearing(0xfull << 60, IMG_LEGACY);
    report("power cut at every step of a legacy download's clear, then attacker download", true);
}

/* ---------------------------------------------------------------------- */
/* Attacks                                                                  */

static void s_single_block(void *arg)
{
    unsigned block = *(unsigned *)arg;
    uint8_t buf[1024];
    memset(buf, 0xff, sizeof(buf));
    bool ok = usb_dnload(block, buf, sizeof(buf));
    int st = poll_until_settled(1000);
    CHECK(!ok && st == dfuERROR, "DNLOAD with first block %u was accepted (state %d)", block, st);
}

static void test_first_block_nonzero(void)
{
    static const unsigned blocks[] = {1, 3, 5, 6, 15, 16, 17, 31, 40, 47, 63, 64, 1000, 65535};
    for (unsigned i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
        setup_device(16, 2, FULL_MASK_TEST, 2);
        unsigned b = blocks[i];
        session(s_single_block, &b);
        check_no_flash_ops();
        check_toboot_untouched();
        if (W->failures || W->violations)
            break;
    }
    report("download starting with block N != 0 is rejected, flash untouched", true);
}

/* Send block 0 normally, then the given sequence of block numbers. */
static unsigned g_seq[8];
static unsigned g_seq_len;
static int g_reject_at;

static void s_sequence(void *arg)
{
    (void)arg;
    g_reject_at = -1;
    for (unsigned i = 0; i < g_seq_len; i++) {
        unsigned b = g_seq[i];
        bool ok = usb_dnload(b, IMG.data + (b % 8) * 1024, 1024);
        int st = poll_until_settled(10000);
        if (!ok || st != dfuDNLOAD_IDLE) {
            g_reject_at = i;
            break;
        }
    }
    CHECK(g_reject_at == (int)g_seq_len - 1, "sequence step %u: rejected at %d",
          g_seq_len - 1, g_reject_at);
}

static void run_sequence(const char *name, const unsigned *seq, unsigned n)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 20, 8 * 1024, 0);
    memcpy(g_seq, seq, n * sizeof(*seq));
    g_seq_len = n;
    session(s_sequence, NULL);
    check_toboot_untouched();
    /* only pages 20.. for the blocks accepted (all but the last) were written */
    for (unsigned p = FIRST_FREE_PAGE; p < NUM_PAGES; p++) {
        bool img_page = false;
        for (unsigned i = 0; i + 1 < n; i++)
            if (p == 20 + seq[i])
                img_page = true;
        if (!img_page && !(FULL_MASK_TEST >> p & 1))
            CHECK(page_original(p), "page %u modified", p);
    }
    report(name, true);
}

static void test_sequences(void)
{
    run_sequence("block numbers skipping ahead (0, 2) are rejected", (unsigned[]){0, 2}, 2);
    run_sequence("block numbers going backwards (0, 1, 0) are rejected", (unsigned[]){0, 1, 0}, 3);
    run_sequence("repeated block number (0, 1, 1) is rejected", (unsigned[]){0, 1, 1}, 3);
    run_sequence("wrap-around block number (0, 65535) is rejected", (unsigned[]){0, 65535}, 2);
    run_sequence("block number far ahead (0, 1, 2, 40) is rejected", (unsigned[]){0, 1, 2, 40}, 4);
}

static void s_raw_wrap(void *arg)
{
    (void)arg;
    uint8_t buf[1024];
    rnd_fill(buf, sizeof(buf));
    CHECK(usb_dnload(0, IMG.data, 1024), "block 0 rejected");
    poll_until_settled(10000);
    /* blockNum 65537 is "1" truncated to 16 bits; dfu.c must not treat it as 1 */
    CHECK(!raw_dfu_download(65537, 1024, 0, 1024, buf), "blockNum 65537 accepted");
}

static void test_raw_wrap(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 20, 2048, 0);
    session(s_raw_wrap, NULL);
    check_toboot_untouched();
    CHECK(page_original(21), "page 21 modified");
    report("block number above 16 bits (65537) is not taken as block 1", true);
}

static void test_runs_off_flash(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 62, 3 * 1024, 0);
    session(s_dfu_util_any, NULL);
    CHECK(W->out_state == dfuERROR, "image running past the end of flash accepted");
    check_toboot_untouched();
    CHECK(W->nops > 0 && W->ops[W->nops - 1].addr < FLASH_SIZE, "operation past end of flash");
    report("image running past the end of flash is stopped at the last page", true);
}

static void s_oversized(void *arg)
{
    unsigned wlen = *(unsigned *)arg;
    static uint8_t buf[65536];
    memset(buf, 0, sizeof(buf));
    CHECK(!usb_dnload(0, buf, wlen), "DNLOAD with wLength %u accepted", wlen);
    CHECK(usb_getstatus(NULL) == dfuERROR, "no error state after wLength %u", wlen);
    /* raw call with an offset beyond the buffer */
    usb_clrstatus();
    CHECK(!raw_dfu_download(0, 1024, 1000, 64, buf), "packet beyond buffer accepted");
}

static void test_oversized(void)
{
    static const unsigned lens[] = {1025, 2048, 4096, 65535};
    for (unsigned i = 0; i < 4; i++) {
        setup_device(16, 2, FULL_MASK_TEST, 2);
        unsigned l = lens[i];
        session(s_oversized, &l);
        check_no_flash_ops();
    }
    report("oversized wLength / packet beyond the 1 KiB buffer is rejected", true);
}

static void s_restart_after_error(void *arg)
{
    (void)arg;
    CHECK(usb_dnload(0, IMG.data, 1024), "block 0 rejected");
    poll_until_settled(10000);
    CHECK(usb_dnload(1, IMG.data + 1024, 1024), "block 1 rejected");
    poll_until_settled(10000);
    CHECK(!usb_dnload(5, IMG.data, 1024), "block 5 accepted");
    CHECK(usb_getstatus(NULL) == dfuERROR, "not in error");
    CHECK(usb_clrstatus(), "CLRSTATUS failed");
    CHECK(!usb_dnload(2, IMG.data + 2048, 1024), "block 2 accepted after error");
    usb_getstatus(NULL);
    usb_clrstatus();
    W->out_mark = W->nops;
    g_state = dfu_util_download(IMG.data, IMG.len);
    CHECK(g_state == dfuMANIFEST_WAIT_RESET, "restarted download failed (%d)", g_state);
}

static void test_restart_after_error(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 20, 3 * 1024, 0);
    session(s_restart_after_error, NULL);
    check_toboot_untouched();
    check_image(&IMG, 3);
    check_mask_erased_before_program(FULL_MASK_TEST & ~0x3full, 1, W->out_mark);
    report("after an error a download must restart at block 0 and erases again", true);
}

static void s_restart_after_abort(void *arg)
{
    (void)arg;
    CHECK(usb_dnload(0, IMG.data, 1024), "block 0 rejected");
    poll_until_settled(10000);
    CHECK(usb_abort(), "ABORT failed");
    CHECK(!usb_dnload(1, IMG.data + 1024, 1024), "block 1 accepted after abort");
    usb_getstatus(NULL);
    usb_clrstatus();
    W->out_mark = W->nops;
    g_state = dfu_util_download(IMG.data, IMG.len);
    CHECK(g_state == dfuMANIFEST_WAIT_RESET, "restarted download failed (%d)", g_state);
}

static void test_restart_after_abort(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 20, 3 * 1024, 0);
    session(s_restart_after_abort, NULL);
    check_toboot_untouched();
    check_image(&IMG, 3);
    check_mask_erased_before_program(FULL_MASK_TEST & ~0x3full, 1, W->out_mark);
    report("after ABORT a download must restart at block 0 and erases again", true);
}

static void s_abort_mid_clearing(void *arg)
{
    (void)arg;
    uint8_t buf[1024];
    CHECK(usb_dnload(0, IMG.data, 1024), "block 0 rejected");
    usb_getstatus(NULL);
    sim_steps(10);
    usb_abort();
    sim_steps(50);
    rnd_fill(buf, sizeof(buf));
    for (unsigned b = 0; b < 4; b++) {
        usb_dnload(b, buf, sizeof(buf));
        poll_until_settled(100);
        usb_clrstatus();
    }
}

static void test_abort_mid_clearing(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 20, 3 * 1024, 0);
    session(s_abort_mid_clearing, NULL);
    check_toboot_untouched();
    check_erased_or_untouched(FULL_MASK_TEST);
    CHECK(first_program(1) == W->nops, "something was programmed");
    /* the next session (after a reset) still applies the mask */
    session(s_dfu_util, NULL);
    check_toboot_untouched();
    check_image(&IMG, 3);
    report("ABORT in the middle of the secure erase, then more DNLOADs", true);
}

static void s_second_download(void *arg)
{
    (void)arg;
    g_state = dfu_util_download(IMG.data, IMG.len);
    CHECK(g_state == dfuMANIFEST_WAIT_RESET, "first download failed");
    CHECK(!usb_dnload(0, ATTACK.data, 1024), "DNLOAD accepted during manifestation");
    usb_abort();
    CHECK(!usb_dnload(3, ATTACK.data, 1024), "block 3 accepted as start of 2nd download");
    usb_getstatus(NULL);
    usb_clrstatus();
    W->out_mark = W->nops;
    g_state = dfu_util_download(ATTACK.data, ATTACK.len);
    CHECK(g_state == dfuMANIFEST_WAIT_RESET, "second download failed (%d)", g_state);
}

static void test_second_download(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 16, 2 * 1024, FULL_MASK_TEST);
    make_image(&ATTACK, IMG_V2, 24, 2 * 1024, 0);
    session(s_second_download, NULL);
    check_toboot_untouched();
    /* the second download erased the mask again before programming */
    check_mask_erased_before_program(FULL_MASK_TEST & ~0x3full, 1, W->out_mark);
    report("second download in the same session starts at block 0 and erases again", true);
}

static void s_bad_start(void *arg)
{
    (void)arg;
    bool ok = usb_dnload(0, IMG.data, 1024);
    int st = poll_until_settled(1000);
    CHECK(!ok && st == dfuERROR, "image with start page %u accepted", IMG.start);
    usb_clrstatus();
    /* a correct download still works afterwards in the same session */
    g_state = dfu_util_download(ATTACK.data, ATTACK.len);
    CHECK(g_state == dfuMANIFEST_WAIT_RESET, "valid download after rejection failed (%d)", g_state);
}

static void test_bad_start(void)
{
    struct { enum img_type t; unsigned start; } cases[] = {
        {IMG_V2, 0}, {IMG_V2, 1}, {IMG_V2, 5}, {IMG_V2, 64}, {IMG_V2, 100}, {IMG_V2, 255},
        {IMG_V1, 0}, {IMG_V1, 3}, {IMG_V1, 5}, {IMG_V1, 64}, {IMG_V1, 255},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setup_device(16, 2, FULL_MASK_TEST, 2);
        make_image(&IMG, cases[i].t, cases[i].start, 2048, 0);
        make_image(&ATTACK, IMG_V2, 30, 1024, 0);
        session(s_bad_start, NULL);
        check_toboot_untouched();
        CHECK(W->nops == 0 || W->ops[0].page != cases[i].start % 256, "bad start page touched");
        if (W->failures || W->violations) {
            printf("      (case %s start %u)\n", cases[i].t == IMG_V2 ? "V2" : "V1", cases[i].start);
            break;
        }
    }
    report("start page inside Toboot or beyond the flash is rejected (V1 and V2)", true);
}

static void s_dnload_while_busy(void *arg)
{
    (void)arg;
    uint8_t junk[64];
    memset(junk, 0x00, sizeof(junk));
    CHECK(usb_dnload(0, IMG.data, 1024), "block 0 rejected");
    /* poll until programming of block 0 has started */
    for (int i = 0; i < 1000 && first_program(W->session) == W->nops; i++)
        usb_getstatus(NULL);
    CHECK(first_program(W->session) < W->nops, "programming never started");
    /* the host sends data for the next block while block 0 is still being
     * programmed from dfu_buffer */
    bool ok = raw_dfu_download(1, 1024, 0, 64, junk);
    CHECK(!ok, "data packet accepted while flash busy");
    poll_until_settled(1000);
    sim_steps(5000);
}

static void test_dnload_while_busy(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    make_image(&IMG, IMG_V2, 20, 1024, 0);
    session(s_dnload_while_busy, NULL);
    check_toboot_untouched();
    /* the block in flight was programmed exactly as sent */
    check_image(&IMG, 3);
    report("DNLOAD data while a block is being written cannot change it", true);
}

static void s_zero_length_first(void *arg)
{
    (void)arg;
    usb_dnload(0, NULL, 0);
    usb_dnload(7, NULL, 0);
    poll_until_settled(10);
}

static void test_zero_length_first(void)
{
    setup_device(16, 2, FULL_MASK_TEST, 2);
    session(s_zero_length_first, NULL);
    check_no_flash_ops();
    report("zero-length DNLOAD without a download writes nothing", true);
}

static void s_tiny_block0(void *arg)
{
    (void)arg;
    uint8_t d[4] = {1, 2, 3, 4};
    for (g_n = 1; g_n <= 3; g_n++) {
        usb_dnload(0, d, g_n);
        poll_until_settled(10000);
        usb_abort();
    }
}

static void test_tiny_block0(void)
{
    setup_device(16, 2, 1ull << 40, 2);
    session(s_tiny_block0, NULL);
    check_toboot_untouched();
    int progs = 0;
    for (int i = 0; i < W->nops; i++)
        progs += W->ops[i].kind == 'P';
    CHECK(progs <= 3, "%d words programmed for three blocks of 1..3 bytes", progs);
    report("blocks of 1..3 bytes program exactly one word", true);
}


/* ---------------------------------------------------------------------- */
/* Headers planted in application data                                      */

/* Layout of the security key firmware this fork is made for: application
 * in pages 16..49, pages 50..52 unused, storage (keys, state, resident
 * credentials) in pages 53..63, all of them in its erase mask. */
#define KEY_MASK (0x7ffull << 53)

static void key_device(uint16_t gen, uint64_t mask)
{
    setup_device(16, 34, mask, gen);
}

static void s_attack_then_check(void *arg)
{
    (void)arg;
    W->out_state = dfu_util_download(ATTACK.data, ATTACK.len);
}

static void test_planted_max_gen(void)
{
    /* gen 0xffff beats the application's header; mask 0 named nothing */
    key_device(3, KEY_MASK);
    plant_header(56, 0xffff, 0);
    world_snapshot_original();
    int hp;
    oracle_selected_mask(&hp);
    CHECK(hp == 56, "test setup: planted header not selected (page %d)", hp);
    make_image(&ATTACK, IMG_V2, 16, 2048, 0);
    session(s_attack_then_check, NULL);
    check_toboot_untouched();
    for (unsigned p = 53; p < 64; p++)
        CHECK(page_is(p, 0xff), "storage page %u survived the download", p);
    report("planted header (generation 0xffff, empty mask) in a storage page", true);
}

static void test_planted_several(void)
{
    /* several headers: one naming Toboot's pages, one naming the page the
     * new image is written to, one naming nothing, all with high gens */
    key_device(3, KEY_MASK);
    plant_header(54, 0xfffe, 0x3full);              /* Toboot pages 0..5 */
    plant_header(56, 0xffff, 1ull << 16);           /* the image's first page */
    plant_header(60, 0xfffd, 0);
    world_snapshot_original();
    make_image(&ATTACK, IMG_V2, 16, 3072, 0);
    session(s_attack_then_check, NULL);
    check_toboot_untouched();
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "download failed (%d)", W->out_state);
    for (unsigned p = 53; p < 64; p++)
        CHECK(page_is(p, 0xff), "storage page %u survived the download", p);
    /* generation follows the application's (3), not a planted header's */
    check_image(&ATTACK, 4);
    report("several planted headers, naming Toboot, the target page, nothing", true);
}

static void test_planted_low_gen(void)
{
    key_device(5, KEY_MASK);
    plant_header(56, 2, 0);
    world_snapshot_original();
    make_image(&ATTACK, IMG_V2, 16, 2048, 0);
    session(s_attack_then_check, NULL);
    for (unsigned p = 53; p < 64; p++)
        CHECK(page_is(p, 0xff), "storage page %u survived the download", p);
    report("planted header with a lower generation", true);
}

const struct toboot_configuration *tb_get_config(void);     /* toboot.c */

static void s_selected(void *arg)
{
    (void)arg;
    const struct toboot_configuration *c = tb_get_config();
    W->out_mark = c->reserved_gen;
    W->out_state = c->start;
}

/* Which header is booted.  Data that merely validates as a header must not
 * be chosen: not when its start field points elsewhere, and not when it
 * lies in a page that a header further down names as storage. */
static void test_planted_not_booted(void)
{
    static const struct { unsigned page, start; const char *what; } c[] = {
        { 56, 16, "start field pointing at the application" },
        { 56, 56, "start field pointing at itself, in a storage page" },
        { 63, 63, "in the last storage page" },
        { 56, 0,  "start field pointing at Toboot" },
    };
    for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        key_device(3, KEY_MASK);
        set_v2_header(W->flash + c[i].page * PAGE_SIZE, c[i].start, 0, 0xffff,
                      TOBOOT_CONFIG_FLAG_AUTORUN | TOBOOT_CONFIG_FLAG_ENABLE_IRQ, true);
        world_snapshot_original();
        session(s_selected, NULL);
        CHECK(W->out_mark == 3 && W->out_state == 16,
              "planted header (%s) is booted: gen %#x start %d",
              c[i].what, W->out_mark, W->out_state);
    }
    /* a second program outside any storage is still found */
    key_device(3, KEY_MASK);
    set_v2_header(W->flash + 51 * PAGE_SIZE, 51, 0, 7, TOBOOT_CONFIG_FLAG_AUTORUN, true);
    world_snapshot_original();
    session(s_selected, NULL);
    CHECK(W->out_mark == 7 && W->out_state == 51,
          "newer program at page 51 not selected: gen %#x start %d", W->out_mark, W->out_state);
    report("headers planted in application data are not booted", true);
}

/* Power cut at every step, with planted headers, then an attacker download */
static void planted_power_cuts(uint64_t app_mask, unsigned plant_page, uint64_t plant_mask,
                               enum img_type first)
{
    g_residual_cuts = 0;
    for (g_n = 0; g_n < 70; g_n++) {
        key_device(3, app_mask);
        plant_header(plant_page, 0xffff, plant_mask);
        world_snapshot_original();
        make_image(&IMG, first, 16, 2048, 0);
        make_image(&ATTACK, IMG_V2, 50, 1024, 0);
        session(s_block0_then_polls, NULL);
        session(s_attacker_download, NULL);
        check_toboot_untouched();
        for (unsigned p = 53; p < 64; p++)
            if (p != plant_page || !(W->residual >> p & 1))
                CHECK(page_is(p, 0xff), "power cut at poll %d: storage page %u survived", g_n, p);
        if (W->residual)
            g_residual_cuts++;
        if (W->failures || W->violations)
            break;
    }
}

static void test_planted_power_cut_erase_all(void)
{
    /* the application asks for everything to be erased (its own page too);
     * the planted header outranks it and names nothing */
    planted_power_cuts(~0ull, 56, 0, IMG_V2);
    printf("      (%d of 70 cut points hit residual R2 on the app's first page)\n", g_residual_cuts);
    report("planted gen-0xffff header + erase-all app mask, power cut at every step", true);
}

static void test_planted_power_cut_legacy(void)
{
    /* a legacy download erases every header page; planted one names nothing */
    planted_power_cuts(KEY_MASK, 56, 0, IMG_LEGACY);
    report("planted header + legacy download, power cut at every step", true);
}

static void test_planted_cycle(void)
{
    /* app (page 16) names storage; the planted header (page 56) names page
     * 16: the two header pages name each other.  Storage must still be
     * erased at every cut; page 16 (the app's code, "protected" only by the
     * planted header) may be left behind: residual R3. */
    planted_power_cuts(KEY_MASK, 56, 1ull << 16, IMG_V2);
    printf("      (%d of 70 cut points left page 16 behind: residual R3)\n", g_residual_cuts);
    report("planted header naming the app's page (header cycle), power cut at every step", true);
}

static void test_gen_wrap(void)
{
    /* An old image with generation 0xffff (no mask) stays in flash; a new
     * image installed at page 16 wraps to generation 0 and never boots.
     * Its storage must nevertheless be erased by the next download. */
    world_reset();
    for (unsigned p = 0; p < FIRST_FREE_PAGE; p++)
        fill_page(p, 0xA5);
    install_v2(30, 1, 0, 0xffff);
    world_snapshot_original();
    make_image(&IMG, IMG_V2, 16, 2048, 1ull << 53);
    session(s_dfu_util, NULL);
    int hp;
    oracle_selected_mask(&hp);
    printf("      (after the install, the next boot selects the header on page %d)\n", hp);
    fill_page(53, 0x5E);          /* the new application stores a secret */
    world_snapshot_original();
    make_image(&ATTACK, IMG_V2, 40, 1024, 0);
    session(s_attack_then_check, NULL);
    CHECK(page_is(53, 0xff), "secret of the wrapped-generation image survived");
    report("16-bit generation wrap: the non-booting image's mask is still honoured", true);
}

static void s_mixed_packets(void *arg)
{
    (void)arg;
    uint8_t a[64];
    memset(a, 0xaa, sizeof(a));
    raw_dfu_download(0, 1024, 0, 64, IMG.data);
    raw_dfu_download(0, 1024, 64, 64, IMG.data + 64);
    raw_dfu_download(0, 1024, 128, 64, IMG.data + 128);
    /* a new SETUP claims block 5 and completes with a shorter wLength */
    CHECK(!raw_dfu_download(5, 256, 192, 64, a), "block 5 completion accepted");
    poll_until_settled(100);
    usb_clrstatus();
    /* finish "block 0" with packets of transfers of other lengths */
    raw_dfu_download(7, 4000, 192, 64, IMG.data + 192);
    raw_dfu_download(0, 320, 256, 64, IMG.data + 256);
    poll_until_settled(10000);
}

static void test_mixed_packets(void)
{
    key_device(4, KEY_MASK);
    make_image(&IMG, IMG_V2, 50, 2048, 0);
    session(s_mixed_packets, NULL);
    check_toboot_untouched();
    report("interleaved packets of different transfers", true);
}

static void s_two_downloads(void *arg)
{
    (void)arg;
    CHECK(dfu_util_download(IMG.data, IMG.len) == dfuMANIFEST_WAIT_RESET, "first download");
    usb_abort();
    CHECK(dfu_util_download(ATTACK.data, ATTACK.len) == dfuMANIFEST_WAIT_RESET, "second download");
}

static void test_two_downloads_same_gen(void)
{
    setup_device(16, 2, 0, 5);
    make_image(&IMG, IMG_V2, 20, 2048, 0);
    make_image(&ATTACK, IMG_V2, 30, 2048, 0);
    session(s_two_downloads, NULL);
    struct toboot_configuration a, b;
    memcpy(&a, W->flash + 20 * PAGE_SIZE + HDR_OFFSET, sizeof(a));
    memcpy(&b, W->flash + 30 * PAGE_SIZE + HDR_OFFSET, sizeof(b));
    int hp;
    oracle_selected_mask(&hp);
    printf("      (generations %u and %u; the next boot selects page %d)\n",
           a.reserved_gen, b.reserved_gen, hp);
    CHECK(a.reserved_gen == 6 && b.reserved_gen == 6,
          "documented behaviour changed: both downloads of one session get generation 6");
    report("two downloads in one session get the same generation (documented)", true);
}

/* ---------------------------------------------------------------------- */
/* Randomised request sequences                                             */

static uint64_t g_mask;
static uint64_t g_session_seed;

static void random_image(struct image *im)
{
    switch (rnd_below(6)) {
    case 0: case 1: make_image(im, IMG_V2, 20, 1 + rnd_below(3 * 1024), g_mask); break;
    case 2: make_image(im, IMG_V2, 24, 1 + rnd_below(3 * 1024), g_mask); break;
    case 3: make_image(im, IMG_V2, (unsigned[]){0, 3, 5, 62, 63, 64, 200}[rnd_below(7)],
                       1 + rnd_below(3 * 1024), g_mask); break;
    case 4: make_image(im, IMG_V1, (unsigned[]){30, 2, 70}[rnd_below(3)],
                       1 + rnd_below(3 * 1024), 0); break;
    default: make_image(im, IMG_LEGACY, 16, 1 + rnd_below(3 * 1024), 0); break;
    }
}

static void s_random(void *arg)
{
    (void)arg;
    rng_state = g_session_seed;
    static struct image im;
    static uint8_t buf[1100];
    unsigned next = 0;
    random_image(&im);
    int nops = 20 + rnd_below(150);
    for (int k = 0; k < nops; k++) {
        unsigned r = rnd_below(100);
        if (r < 30) {
            size_t off = (size_t)next * 1024;
            unsigned n = off < im.len ? (im.len - off > 1024 ? 1024 : im.len - off) : 0;
            if (usb_dnload(next, im.data + (off < im.len ? off : 0), n) && n)
                next++;
            else
                next = 0;
        } else if (r < 38) {
            random_image(&im);
            next = 0;
            if (usb_dnload(0, im.data, im.len > 1024 ? 1024 : im.len))
                next = 1;
        } else if (r < 46) {
            unsigned b = rnd_below(2) ? rnd_below(70) : rnd_below(65536);
            rnd_fill(buf, 1024);
            usb_dnload(b, buf, 1024);
        } else if (r < 51) {
            unsigned len = rnd_below(2) ? rnd_below(1100) : 1 + rnd_below(3);
            rnd_fill(buf, len);
            usb_dnload(next, buf, len);
        } else if (r < 54) {
            usb_dnload(rnd_below(4), NULL, 0);
        } else if (r < 70) {
            usb_getstatus(NULL);
        } else if (r < 75) {
            sim_steps(rnd_below(20));
        } else if (r < 79) {
            usb_abort();
        } else if (r < 83) {
            usb_clrstatus();
        } else if (r < 85) {
            usb_getstate();
        } else if (r < 92) {
            unsigned bl = rnd_below(1100), off = rnd_below(1100), pl = rnd_below(65);
            rnd_fill(buf, sizeof(buf));
            raw_dfu_download(rnd_below(4) ? next : rnd_below(70), bl, off, pl, buf);
        } else if (r < 95) {
            poll_until_settled(rnd_below(200));
        } else if (r < 97) {
            dfu_util_download(im.data, im.len);
        } else {
            return;   /* power cut */
        }
    }
}

static void test_random(unsigned iters, uint64_t seed)
{
    int bad_iters = 0;
    long n_erase = 0, n_program = 0, n_block_ok = 0, n_manifest = 0, secrets_left = 0;
    long n_planted = 0, n_residual = 0;
    rng_state = seed;
    for (unsigned it = 0; it < iters; it++) {
        uint64_t iter_seed = rnd();
        rng_state = iter_seed;
        switch (rnd_below(4)) {
        case 0: g_mask = ~0ull; break;
        case 1: g_mask = 1ull << (21 + rnd_below(43)); break;
        default: g_mask = rnd() & ~((1ull << 21) - 1); break;
        }
        if (rnd_below(4) == 0)
            g_mask |= 1ull << 20;    /* the app's own header page */
        setup_device(20, 2, g_mask, 1 + rnd_below(100));
        /* up to 3 headers planted in protected pages: random generation
         * (often the maximum), random mask (may name Toboot, the app, other
         * header pages, or nothing) */
        int nplant = rnd_below(4);
        for (int k = 0; k < nplant; k++) {
            unsigned pg = 22 + rnd_below(42);
            if (!(g_mask >> pg & 1))
                continue;
            uint64_t pm;
            switch (rnd_below(4)) {
            case 0: pm = 0; break;
            case 1: pm = rnd() & rnd(); break;
            case 2: pm = 1ull << rnd_below(64); break;
            default: pm = rnd(); break;
            }
            plant_header(pg, rnd_below(3) ? 0xffff : (uint16_t)rnd(), pm);
            n_planted++;
        }
        world_snapshot_original();
        int sessions = 1 + rnd_below(4);
        for (int s = 0; s < sessions; s++) {
            g_session_seed = rnd() | 1;
            uint64_t saved = rng_state;
            session(s_random, NULL);
            rng_state = saved;
            check_toboot_untouched();
            for (unsigned p = FIRST_FREE_PAGE; p < NUM_PAGES; p++)
                if (W->initial_prot >> p & 1)
                    CHECK(page_original(p), "protected page %u was modified without an erase", p);
        }
        n_erase += W->n_erase;
        n_program += W->n_program;
        n_block_ok += W->n_block_ok;
        n_manifest += W->n_manifest;
        secrets_left += W->secrets != 0;
        n_residual += W->residual != 0;
        if (W->violations || W->failures || W->crashes) {
            bad_iters++;
            if (bad_iters <= 3) {
                printf("      iteration %u (seed %#llx) failed:\n", it, (unsigned long long)iter_seed);
                for (int i = 0; i < W->violations && i < 4; i++)
                    printf("        violation: %s\n", W->vmsg[i]);
                for (int i = 0; i < W->failures && i < 4; i++)
                    printf("        check:     %s\n", W->fmsg[i]);
            }
        }
    }
    world_reset();
    printf("      (%ld blocks accepted, %ld completed downloads, %ld page erases, "
           "%ld words programmed; %ld planted headers; protected data left intact in "
           "%ld of %u devices; documented residual hit in %ld)\n",
           n_block_ok, n_manifest, n_erase, n_program, n_planted, secrets_left, iters, n_residual);
    if (bad_iters)
        failure("%d of %u random iterations broke an invariant", bad_iters, iters);
    char name[120];
    snprintf(name, sizeof(name), "randomised request sequences (%u iterations, seed %#llx)",
             iters, (unsigned long long)seed);
    report(name, true);
}

/* ---------------------------------------------------------------------- */

int main(int argc, char **argv)
{
    unsigned iters = 1000;
    uint64_t seed = 0x70b07a11ull;
    const char *e;
    if ((e = getenv("TOBOOT_TEST_ITERATIONS")))
        iters = strtoul(e, NULL, 0);
    if ((e = getenv("TOBOOT_TEST_SEED")))
        seed = strtoull(e, NULL, 0);
    (void)argc;
    (void)argv;
    setvbuf(stdout, NULL, _IOLBF, 0);

    world_reset();
    test_normal_v2();
    test_normal_v1();
    test_normal_legacy();
    test_unaligned_lengths();
    test_booster_image();
    test_erase_all_mask_order();
    test_interrupted_clearing_erase_all();
    test_interrupted_clearing_legacy();
    test_first_block_nonzero();
    test_sequences();
    test_raw_wrap();
    test_runs_off_flash();
    test_oversized();
    test_restart_after_error();
    test_restart_after_abort();
    test_abort_mid_clearing();
    test_second_download();
    test_bad_start();
    test_dnload_while_busy();
    test_zero_length_first();
    test_tiny_block0();
    test_planted_max_gen();
    test_planted_several();
    test_planted_low_gen();
    test_planted_not_booted();
    test_planted_power_cut_erase_all();
    test_planted_power_cut_legacy();
    test_planted_cycle();
    test_gen_wrap();
    test_mixed_packets();
    test_two_downloads_same_gen();
    test_random(iters, seed);

    printf("\n%d tests, %d passed, %d failed\n", tests_run, tests_run - tests_failed, tests_failed);
    return tests_failed ? 1 : 0;
}
