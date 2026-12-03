/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de>
 *
 * Host-side unit tests for toboot/dfu.c (with toboot/toboot.c), driven
 * through the same entry points that usb_dev.c uses.  See sim.c for the
 * flash model and the invariants (I1..I6) checked on every flash operation
 * and at every power cut.
 *
 * The same tests are built against the earlier versions in variants/; there
 * APP_MAGIC is Toboot's V2 magic, because those versions only install Toboot
 * images.  Lines starting with "info" report observations and do not count
 * as tests.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dfu.h"
#include "toboot-api.h"
#include "sim.h"

_Static_assert(HASH_OFFSET == offsetof(struct toboot_configuration, reserved_hash), "header layout");
_Static_assert(GEN_OFFSET == offsetof(struct toboot_configuration, reserved_gen), "header layout");
_Static_assert(START_OFFSET == offsetof(struct toboot_configuration, start), "header layout");
_Static_assert(STRICT_MAGIC == TOBOOT_STRICT_MAGIC, "magic");

/* The magic this build does NOT install (Toboot's for the current sources). */
#define OTHER_MAGIC (APP_MAGIC == STRICT_MAGIC ? V2_MAGIC : STRICT_MAGIC)
#define VARIANT_BUILD (APP_MAGIC != STRICT_MAGIC)
#if APP_MAGIC != STRICT_MAGIC
#define VARIANT_BUILD_C 1
#else
#define VARIANT_BUILD_C 0
#endif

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

struct image {
    size_t len;
    uint8_t data[APP_SIZE + 4 * PAGE_SIZE];
};

static void set_header(uint8_t *img, uint32_t magic, unsigned start, uint64_t mask, bool sign)
{
    struct toboot_configuration c;
    memset(&c, 0, sizeof(c));
    c.magic = magic;
    c.start = (uint8_t)start;
    c.config = TOBOOT_CONFIG_FLAG_AUTORUN;
    c.erase_mask_lo = (uint32_t)mask;
    c.erase_mask_hi = (uint32_t)(mask >> 32);
    memcpy(img + HDR_OFFSET, &c, sizeof(c));
    if (sign)
        put32(img + HDR_OFFSET + HASH_OFFSET, xxh32_hdr(img + HDR_OFFSET));
}

/* An application image as the firmware build produces it: linked at 0x2000,
 * vectors, header with start 8 and an erase mask (ignored by toboot-strict),
 * hash left 0 for the bootloader to fill in. */
static void make_image(struct image *im, size_t len)
{
    memset(im, 0, sizeof(*im));
    im->len = len;
    rnd_fill(im->data, len);
    put32(im->data, RAM_END);
    put32(im->data + 4, APP_BASE + 0x101);
    if (len >= HDR_OFFSET + HDR_SIZE)
        set_header(im->data, APP_MAGIC, APP_PAGE, ~0ull << 53, false);
}

/* A program for page 16 (linked at 0x4000), as upstream Toboot loads it:
 * kind 0 Toboot V2 header with start 16, 1 V1 header naming page 16,
 * 2 no header (legacy). */
static void make_image16(struct image *im, size_t len, int kind)
{
    memset(im, 0, sizeof(*im));
    im->len = len;
    rnd_fill(im->data, len);
    put32(im->data, RAM_END - 0x100);
    put32(im->data + 4, 0x4000 + 0x141);
    if (len < HDR_OFFSET + HDR_SIZE)
        return;
    if (kind == 0) {
        set_header(im->data, V2_MAGIC, 16, ~0ull, false);
    } else {
        put32(im->data + 0x94, kind == 1 ? 0x70b0 : 0);
        put32(im->data + 0x98, kind == 1 ? 0x00106fb0 : 0);
    }
}

static void fill_page(unsigned page, uint8_t tag)
{
    uint8_t *p = W->flash + page * PAGE_SIZE;
    for (unsigned i = 0; i < PAGE_SIZE; i++)
        p[i] = (uint8_t)(tag ^ (i * 7) ^ (page << 3));
}

/* Standard device: bootloader in pages 0..7, an installed application in
 * pages 8..8+app_pages-1 (signed header, mask `mask`), and data ("secrets")
 * in every page from `storage_from` up. */
static void setup_device(unsigned app_pages, unsigned storage_from, uint64_t mask)
{
    world_reset();
    for (unsigned p = 0; p < APP_PAGE; p++)
        fill_page(p, 0xA5);
    if (app_pages) {
        uint8_t *p = W->flash + APP_BASE;
        rnd_fill(p, app_pages * PAGE_SIZE);
        put32(p, RAM_END);
        put32(p + 4, APP_BASE + 0x201);
        set_header(p, APP_MAGIC, APP_PAGE, mask, false);
        p[HDR_OFFSET + GEN_OFFSET] = 1;   /* as installed by a Toboot that counts */
        put32(p + HDR_OFFSET + HASH_OFFSET, xxh32_hdr(p + HDR_OFFSET));
    }
    for (unsigned p = storage_from; p < NUM_PAGES; p++)
        fill_page(p, 0x5E);
    world_snapshot_original();
}

static void setup_default(void)
{
    setup_device(10, 53, ~0ull << 53);
}

/* As setup_default(), but with a page-16 program installed (marker at
 * 0x2000, Toboot V2 header at page 16) instead of a page-8 one. */
static void setup_page16_installed(void)
{
    setup_device(0, 53, 0);
    uint8_t *p = W->flash + 16 * PAGE_SIZE;
    rnd_fill(p, 10 * PAGE_SIZE);
    put32(p, RAM_END - 0x100);
    put32(p + 4, 0x4000 + 0x141);
    set_header(p, APP_MAGIC == STRICT_MAGIC ? V2_MAGIC : APP_MAGIC, 16, ~0ull, true);
    if (APP_MAGIC == STRICT_MAGIC)
        put32(W->flash + APP_BASE, PAGE16_MARKER);
    world_snapshot_original();
}

/* ---------------------------------------------------------------------- */
/* Checks                                                                   */

static bool page_original(unsigned page)
{
    return !memcmp(W->flash + page * PAGE_SIZE, W->original + page * PAGE_SIZE, PAGE_SIZE);
}

static void check_bootloader_untouched(void)
{
    for (unsigned p = 0; p < APP_PAGE; p++)
        CHECK(page_original(p), "bootloader page %u was modified", p);
}

static void check_no_flash_ops(void)
{
    CHECK(W->nops == 0, "expected no flash operation, saw %d (first: %c page %u)",
          W->nops, W->nops ? W->ops[0].kind : '-', W->nops ? W->ops[0].page : 0);
}

/* No word programmed, apart from the invalidation (0 over 0x2000 and 0x2094
 * before the erase of page 8). */
static void check_no_program(void)
{
    for (int i = 0; i < W->nops; i++)
        if (W->ops[i].kind == 'P' &&
            !(W->ops[i].data == 0 &&
              (W->ops[i].addr == APP_BASE || W->ops[i].addr == APP_BASE + HDR_OFFSET))) {
            CHECK(0, "unexpected program at %#x", W->ops[i].addr);
            return;
        }
}

static void check_app_untouched(void)
{
    for (unsigned p = APP_PAGE; p < NUM_PAGES; p++)
        CHECK(page_original(p), "application page %u was modified", p);
}

static void s_config(void *arg);

/* The bootloader's own boot decision in a fresh session: the page it would
 * start (8 or 16), 0 if it stays in the bootloader.  For the earlier
 * versions, tb_get_config() plus the vector check of their main.c. */
static unsigned device_boot_page(void)
{
    session(s_config, NULL);
    return W->out_n;
}

/* The image is installed at page `base` (header hash/gen aside), every
 * other application byte is erased (but the page-16 marker), and both the
 * oracle and the bootloader would start it. */
static void check_installed_at(const struct image *im, unsigned base)
{
    const uint8_t *f = W->flash + APP_BASE;
    size_t off = (base - APP_PAGE) * PAGE_SIZE, bad = APP_SIZE;
    for (size_t i = 0; i < APP_SIZE; i++) {
        size_t o = i % PAGE_SIZE;
        if ((i / PAGE_SIZE == 0 || i / PAGE_SIZE == 8) &&
            ((o >= HDR_OFFSET + GEN_OFFSET && o < HDR_OFFSET + GEN_OFFSET + 2) ||
             (o >= HDR_OFFSET + HASH_OFFSET && o < HDR_OFFSET + HDR_SIZE)))
            continue;
        uint8_t want = i >= off && i - off < im->len ? im->data[i - off] : 0xff;
        if (!VARIANT_BUILD && base == 16 && i < 4)
            want = (uint8_t)(PAGE16_MARKER >> (8 * i));
        if (f[i] != want) {
            bad = i;
            break;
        }
    }
    CHECK(bad == APP_SIZE, "application area differs from the expected content at %#zx (got %02x)",
          APP_BASE + bad, bad < APP_SIZE ? f[bad] : 0);
    CHECK(oracle_boot_page() == base, "oracle: page %u is not bootable after a complete download", base);
    unsigned d = device_boot_page();
    CHECK(d == base, "the bootloader would start page %u, expected %u", d, base);
}

static void check_installed(const struct image *im)
{
    check_installed_at(im, APP_PAGE);
}

static void check_not_bootable(const char *when)
{
    CHECK(oracle_boot_page() == 0, "oracle: page %u is bootable %s", oracle_boot_page(), when);
    unsigned d = device_boot_page();
    CHECK(d == 0, "the bootloader would start page %u %s", d, when);
}

/* In session `s`, all application pages were erased (ascending from page 8)
 * before the first program, starting at op index `from`. */
static void check_full_erase_first(int s, int from)
{
    uint64_t seen = 0;
    unsigned expect = APP_PAGE;
    bool ordered = true;
    int i;
    for (i = from; i < W->nops; i++) {
        if (W->ops[i].session != s)
            continue;
        if (W->ops[i].kind == 'P' && W->ops[i].data == 0 && !seen &&
            (W->ops[i].addr == APP_BASE || W->ops[i].addr == APP_BASE + HDR_OFFSET))
            continue;   /* invalidation of the installed program */
        if (W->ops[i].kind == 'P')
            break;
        seen |= 1ull << W->ops[i].page;
        if (W->ops[i].page != expect)
            ordered = false;
        expect++;
    }
    CHECK((APP_MASK & ~seen) == 0, "pages %#llx not erased before the first program",
          (unsigned long long)(APP_MASK & ~seen));
    CHECK(ordered, "the erase did not go page 8, 9, ..., 63");
}

static int ops_in_session(int s, char kind)
{
    int n = 0;
    for (int i = 0; i < W->nops; i++)
        n += W->ops[i].session == s && W->ops[i].kind == kind;
    return n;
}

/* ---------------------------------------------------------------------- */
/* Test runner                                                              */

static int tests_run, tests_failed, tests_skipped;

/* Results of several worlds in one test, and of the current world */
static int sub_bad, sub_v[7], sub_checks;
static char sub_msg[400];

static void sub_begin(void)
{
    sub_bad = 0;
    sub_checks = 0;
    memset(sub_v, 0, sizeof(sub_v));
    sub_msg[0] = 0;
}

static void sub_end(const char *what)
{
    for (int i = 0; i < 7; i++)
        sub_v[i] += W->vclass[i];
    sub_checks += W->failures;
    if ((W->violations || W->failures || W->crashes) && !sub_bad++) {
        snprintf(sub_msg, sizeof(sub_msg), "%s: %s", what,
                 W->violations ? W->vmsg[0] : W->failures ? W->fmsg[0] : "crash");
    }
}

static void report(const char *name)
{
    bool bad = W->failures || W->crashes || W->violations || sub_bad;
    tests_run++;
    if (bad)
        tests_failed++;
    printf("%s %s", bad ? "FAIL" : "ok  ", name);
    if (bad) {
        static const char *cls[] = { "MSC", "I1", "I2", "I3", "I4", "I5", "I6" };
        printf("  (");
        for (int i = 0; i < 7; i++)
            if (sub_v[i] + W->vclass[i])
                printf("%s %d, ", cls[i], sub_v[i] + W->vclass[i]);
        printf("%d check failures%s)", sub_checks + W->failures,
               sub_bad ? ", over several cases" : "");
    }
    printf("\n");
    if (bad) {
        if (sub_bad)
            printf("      %d case(s) failed; first: %s\n", sub_bad, sub_msg);
        for (int i = 0; i < W->violations && i < 3; i++)
            printf("      violation: %s\n", W->vmsg[i]);
        for (int i = 0; i < W->failures && i < 3; i++)
            printf("      check:     %s\n", W->fmsg[i]);
    }
    sub_begin();
}

static void sub_report(const char *name)
{
    world_reset();
    report(name);
}

/* ---------------------------------------------------------------------- */
/* Sessions                                                                 */

static struct image IMG, IMG2;

static void s_dfu_util(void *arg)
{
    const struct image *im = arg ? arg : &IMG;
    W->out_state = dfu_util_download(im->data, im->len);
    W->out_status = last_status();
}

const struct toboot_configuration *tb_get_config(void);

static void s_config(void *arg)
{
    (void)arg;
    const struct toboot_configuration *c = tb_get_config();
    unsigned page = c->start;
#if VARIANT_BUILD_C
    /* upstream main.c: SP in RAM, entry in [0x2000, 0x10000) */
    uint32_t sp = get32(W->flash + page * PAGE_SIZE), entry = get32(W->flash + page * PAGE_SIZE + 4);
    if (page >= NUM_PAGES || sp < RAM_START || sp > RAM_END || entry < 0x2000 || entry >= FLASH_SIZE)
        page = 0;
#endif
    W->out_n = page;
}

/* Download, power cut wherever cut_at_op / cut_at_request says, then a
 * fresh session downloads IMG2 completely. */
static void cut_then_redownload(void)
{
    session(s_dfu_util, &IMG);
    unsigned o = oracle_boot_page();
    unsigned d = device_boot_page();
    CHECK(d == o, "after the cut the bootloader would start page %u, the oracle says %u", d, o);
    W->cut_mode = CUT_ERASED;
    session(s_dfu_util, &IMG2);
    int s = W->session;
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "download after the power cut ended in state %d",
          W->out_state);
    check_full_erase_first(s, 0);
    check_installed(&IMG2);
    check_bootloader_untouched();
}

/* ---------------------------------------------------------------------- */
/* Normal downloads                                                         */

static void test_normal(void)
{
    static const size_t sizes[] = { HDR_OFFSET + HDR_SIZE, 300, 1024, 1025, 3000, 3072,
                                    20000, APP_SIZE - 1, APP_SIZE };
    sub_begin();
    for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        setup_default();
        make_image(&IMG, sizes[k]);
        session(s_dfu_util, NULL);
        CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "download ended in state %d", W->out_state);
        check_full_erase_first(1, 0);
        check_installed(&IMG);
        check_bootloader_untouched();
        char what[60];
        snprintf(what, sizeof(what), "%zu bytes", sizes[k]);
        sub_end(what);
    }
    sub_report("complete downloads of 172 bytes .. 56 KiB install the image and erase the rest");
}

static void test_order(void)
{
    sub_begin();
    for (int kind = 0; kind < 2; kind++) {
        setup_default();
        if (kind)
            make_image16(&IMG, 3 * PAGE_SIZE + 100, 0);
        else
            make_image(&IMG, 3 * PAGE_SIZE + 100);
        session(s_dfu_util, NULL);
        check_full_erase_first(1, 0);
        CHECK(ops_in_session(1, 'E') == (int)APP_BLOCKS, "%d erases, expected %u",
              ops_in_session(1, 'E'), APP_BLOCKS);
        /* the commit word (page 8: the header magic at 0x2094; page 16: the
         * marker at 0x2000) is the last word programmed, and only once */
        uint32_t commit = kind ? APP_BASE : APP_BASE + HDR_OFFSET;
        int nc = 0;
        for (int i = 0; i < W->nops; i++)
            nc += W->ops[i].kind == 'P' && W->ops[i].addr == commit && W->ops[i].data != 0;
        CHECK(nc == 1 && W->ops[W->nops - 1].kind == 'P' && W->ops[W->nops - 1].addr == commit,
              "the commit word at %#x is not written exactly once, last", commit);
        check_installed_at(&IMG, kind ? 16 : 8);
        sub_end(kind ? "page-16 program" : "page-8 program");
    }
    sub_report("erase pages 8..63 in order before any program; the commit word "
               "(page 8: header magic, page 16: marker at 0x2000) is written last");
}

static void test_kinds(void)
{
    static const char *names[] = { "Toboot V2 header, start 16", "V1 header, page 16", "no header" };
    sub_begin();
    for (int kind = 0; kind < 3; kind++) {
        setup_default();
        make_image16(&IMG, 9000, kind);
        session(s_dfu_util, NULL);
        CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "%s: state %d", names[kind], W->out_state);
        check_full_erase_first(1, 0);
        check_installed_at(&IMG, 16);
        sub_end(names[kind]);
    }
    /* the largest page-16 program: 48 blocks; 49 are refused */
    setup_default();
    make_image16(&IMG, 48 * PAGE_SIZE, 0);
    session(s_dfu_util, NULL);
    check_installed_at(&IMG, 16);
    sub_end("48 blocks");
    setup_default();
    make_image16(&IMG, 48 * PAGE_SIZE + 1, 2);
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuERROR && W->out_status == errADDRESS, "49 blocks: state %d status %d",
          W->out_state, W->out_status);
    check_not_bootable("after a refused 49-block page-16 download");
    sub_end("49 blocks");
    sub_report("Toboot programs for page 16 (V2 start 16, V1, legacy) are installed at page 16 "
               "after the same full erase");
}

/* A page-8 program whose bytes at 0x4000 look like a page-16 program (sane
 * vectors, or a whole Toboot V2 header): complete, it is started at page 8;
 * cut anywhere in its download, nothing is started, in particular not the
 * middle of the firmware at page 16. */
static void test_page16_inside_page8_image(void)
{
    sub_begin();
    for (int kind = 0; kind < 3; kind++) {
        setup_default();
        make_image(&IMG, 20 * PAGE_SIZE);
        struct image p16;
        make_image16(&p16, PAGE_SIZE, kind);
        memcpy(IMG.data + 8 * PAGE_SIZE, p16.data, PAGE_SIZE);
        if (kind == 0)   /* signed, as if the bootloader had installed it */
            put32(IMG.data + 8 * PAGE_SIZE + HDR_OFFSET + HASH_OFFSET,
                  xxh32_hdr(IMG.data + 8 * PAGE_SIZE + HDR_OFFSET));
        session(s_dfu_util, NULL);
        int nops = W->nops;
        check_installed(&IMG);
        sub_end("complete");
        for (int k = 0; k < nops; k += (k < 60 || k > nops - 300) ? 1 : 97) {
            setup_default();
            W->cut_at_op = k;
            session(s_dfu_util, NULL);
            unsigned d = device_boot_page();
            bool unchanged = !memcmp(W->flash, W->original, FLASH_SIZE);
            CHECK(d == 0 || (d == 8 && (k == nops - 1 || unchanged)),
                  "cut at op %d: the bootloader would start page %u", k, d);
            sub_end("cut");
        }
    }
    sub_report("a page-8 program with page-16-like bytes at 0x4000 is never started at page 16");
}

/* A power cut while the commit word is programmed: with every value it can
 * leave (the final value with any set of bits still 1, or still erased),
 * nothing is bootable.  The values are tried exhaustively on the flash
 * contents of a download cut right there. */
static uint32_t g_commit_addr, g_commit_value;

static void s_commit_values(void *arg)
{
    (void)arg;
    const struct toboot_configuration *tb_get_config(void);
    uint32_t zeros = ~g_commit_value, m = 0;
    long bad = 0, n = 0;
    do {      /* every subset m of the zero bits of the final value */
        m = (m - zeros) & zeros;
        uint32_t v = g_commit_value | m;
        if (v == g_commit_value)
            continue;
        put32(W->flash + g_commit_addr, v);
        n++;
        if (tb_get_config()->start != 0 || oracle_boot_page() != 0)
            bad++;
    } while (m);
    put32(W->flash + g_commit_addr, 0xffffffff);
    W->out_n = bad;
    W->out_status = n;
}

static void test_commit_cut(void)
{
    sub_begin();
    for (int kind = 0; kind < 2; kind++) {
        setup_default();
        if (kind)
            make_image16(&IMG, 5000, 2);
        else
            make_image(&IMG, 5000);
        session(s_dfu_util, NULL);
        int nops = W->nops;
        g_commit_addr = W->ops[nops - 1].addr;
        g_commit_value = get32(W->flash + g_commit_addr);
        /* cut at the commit write: nothing written, random partial values */
        for (int c = 0; c < 20; c++) {
            setup_default();
            W->cut_at_op = nops - 1;
            W->cut_mode = c ? CUT_PARTIAL : CUT_OLD;
            W->cut_program_bits = c > 1 ? (uint32_t)rnd() & ~g_commit_value : 0;
            session(s_dfu_util, NULL);
            unsigned d = device_boot_page();
            CHECK(W->cut_program_value == g_commit_value || d == 0,
                  "commit word left as %#x: the bootloader would start page %u",
                  W->cut_program_value, d);
        }
        /* every partial value, on the flash of that download */
        W->out_n = -1;
        session(s_commit_values, NULL);
        CHECK(W->out_n == 0, "%d of %d partly written commit words (%#x at %#x) leave something bootable",
              W->out_n, W->out_status, g_commit_value, g_commit_addr);
        printf("info %s: commit word %#x at %#x, %d partly written values tried\n",
               kind ? "page-16 program" : "page-8 program", g_commit_value, g_commit_addr,
               W->out_status);
        sub_end(kind ? "page-16 program" : "page-8 program");
    }
    sub_report("a power cut while the commit word is written leaves nothing bootable, "
               "whatever bits of it are written");
}

/* The boot rules on hand-made flash contents. */
static void test_boot_rules(void)
{
    struct image a, b;
    sub_begin();
    for (int c = 0; c < 13; c++) {
        setup_device(0, NUM_PAGES, 0);
        memset(W->flash + APP_BASE, 0xff, APP_SIZE);
        make_image(&a, PAGE_SIZE);
        set_header(a.data, APP_MAGIC, 8, 0, true);
        make_image16(&b, PAGE_SIZE, 2);
        unsigned want = 0;
        switch (c) {
        case 0: /* page-8 program and a legacy-looking page 16 */
            memcpy(W->flash + APP_BASE, a.data, PAGE_SIZE);
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            want = 8;
            break;
        case 1: /* the same with the header magic (the commit word) missing */
            memcpy(W->flash + APP_BASE, a.data, PAGE_SIZE);
            put32(W->flash + APP_BASE + HDR_OFFSET, 0xffffffff);
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            break;
        case 2: /* a page-16 program without the marker */
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            break;
        case 3: /* marker and page-16 program */
            put32(W->flash + APP_BASE, PAGE16_MARKER);
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            want = 16;
            break;
        case 4: /* marker, page 16 with a Toboot V2 header naming page 17 */
            put32(W->flash + APP_BASE, PAGE16_MARKER);
            set_header(b.data, V2_MAGIC, 17, 0, true);
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            break;
        case 5: /* marker, page 16 with a Toboot V2 header with a wrong hash */
            put32(W->flash + APP_BASE, PAGE16_MARKER);
            set_header(b.data, V2_MAGIC, 16, 0, true);
            b.data[HDR_OFFSET + HASH_OFFSET] ^= 1;
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            break;
        case 6: /* page-8 program with a wrong hash */
            a.data[HDR_OFFSET + HASH_OFFSET] ^= 1;
            memcpy(W->flash + APP_BASE, a.data, PAGE_SIZE);
            break;
        case 7: /* page-8 program, stack pointer outside RAM (hash valid) */
            put32(a.data, 0x20002004);
            memcpy(W->flash + APP_BASE, a.data, PAGE_SIZE);
            break;
        case 8: /* page-8 program, reset vector in the bootloader */
            put32(a.data + 4, 0x1fff);
            memcpy(W->flash + APP_BASE, a.data, PAGE_SIZE);
            break;
        case 9: /* page-8 program, reset vector past the flash */
            put32(a.data + 4, 0x10001);
            memcpy(W->flash + APP_BASE, a.data, PAGE_SIZE);
            break;
        case 10: /* page-16 program with the marker missing one bit */
            put32(W->flash + APP_BASE, PAGE16_MARKER & ~0x10u);
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            break;
        case 11: /* marker, page-16 program whose reset vector lies in pages 8..15 */
            put32(W->flash + APP_BASE, PAGE16_MARKER);
            put32(b.data + 4, 0x2101);
            memcpy(W->flash + 0x4000, b.data, PAGE_SIZE);
            break;
        case 12: /* page-8 program, header magic cleared to 0 (invalidated) */
            put32(a.data + HDR_OFFSET, 0);
            memcpy(W->flash + APP_BASE, a.data, PAGE_SIZE);
            break;
        }
        world_snapshot_original();
        unsigned d = device_boot_page();
        CHECK(d == want, "case %d: the bootloader would start page %u, expected %u", c, d, want);
        CHECK(oracle_boot_page() == want, "case %d: oracle says %u", c, oracle_boot_page());
        sub_end("boot rule");
    }
    sub_report("boot rules: page 8 first; page 16 only with the marker at 0x2000 and a valid program");
}

static void test_erases_whatever_installed(void)
{
    /* No application, an application without mask, one with a full mask,
     * and data in every page */
    static const uint64_t masks[] = { 0, ~0ull, 1ull << 63 };
    sub_begin();
    for (unsigned k = 0; k < 4; k++) {
        if (k < 3)
            setup_device(4, 12, masks[k]);
        else
            setup_device(0, APP_PAGE, 0);
        make_image(&IMG, 2000);
        session(s_dfu_util, NULL);
        check_full_erase_first(1, 0);
        check_installed(&IMG);
        sub_end(k < 3 ? "installed app" : "no app, data everywhere");
    }
    sub_report("every download erases the whole application area, whatever is installed");
}

static void test_only_block0(void)
{
    setup_default();
    make_image(&IMG, 600);
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "state %d", W->out_state);
    check_installed(&IMG);
    report("a download of only block 0 (600 bytes) erases all and installs it");
}

static void test_unaligned_final(void)
{
    sub_begin();
    for (unsigned extra = 1; extra <= 3; extra++) {
        setup_default();
        make_image(&IMG, 2 * PAGE_SIZE + extra);
        session(s_dfu_util, NULL);
        check_installed(&IMG);
        CHECK(W->flash[APP_BASE + 2 * PAGE_SIZE + extra - 1] == IMG.data[2 * PAGE_SIZE + extra - 1],
              "last byte of a %u-byte final block not written", extra);
        sub_end("final block");
    }
    sub_report("final block of 1..3 bytes is written completely, padded with 0xFF");
}

/* ---------------------------------------------------------------------- */
/* Power cuts                                                               */

static const struct { enum cut_mode mode; double q; const char *name; } cut_models[] = {
    { CUT_ERASED, 0, "erased" },
    { CUT_OLD, 0, "unchanged" },
    { CUT_PARTIAL, 0, "every byte ORed with a random byte" },
    { CUT_BITS, 0.0005, "each bit set with p=0.0005" },
    { CUT_BITS, 0.01, "each bit set with p=0.01" },
    { CUT_BITS, 0.2, "each bit set with p=0.2" },
};
#define N_CUT_MODELS (sizeof(cut_models) / sizeof(cut_models[0]))

static void test_power_cut_every_op(void)
{
    int nops = 0;
    sub_begin();
    for (int inst = 0; inst < 2; inst++) {
        /* count the operations of one download */
        if (inst)
            setup_page16_installed();
        else
            setup_default();
        make_image(&IMG, 3 * PAGE_SIZE + 10);
        rng_state = 0x1234;
        make_image(&IMG2, 2 * PAGE_SIZE);
        session(s_dfu_util, NULL);
        nops = W->nops;
        for (unsigned m = 0; m < N_CUT_MODELS; m++)
            for (int k = 0; k < nops; k++) {
                if (inst)
                    setup_page16_installed();
                else
                    setup_default();
                W->cut_mode = cut_models[m].mode;
                W->cut_q = cut_models[m].q;
                W->cut_at_op = k;
                cut_then_redownload();
                char what[120];
                snprintf(what, sizeof(what), "%s installed, cut at op %d, %s",
                         inst ? "page-16 program" : "page-8 program", k, cut_models[m].name);
                sub_end(what);
            }
    }
    char name[200];
    snprintf(name, sizeof(name), "power cut at each of the %d flash operations of a download, "
             "page-8 or page-16 program installed, %zu models of a cut erase/write, then a new "
             "download", nops, N_CUT_MODELS);
    sub_report(name);
}

static void test_power_cut_every_request(void)
{
    setup_default();
    make_image(&IMG, 3 * PAGE_SIZE + 10);
    rng_state = 0x4321;
    make_image(&IMG2, 2 * PAGE_SIZE);
    session(s_dfu_util, NULL);
    int nreq = W->request;
    sub_begin();
    for (unsigned m = 0; m < 2; m++)
        for (int r = 0; r <= nreq; r++) {
            setup_default();
            W->cut_mode = m ? CUT_OLD : CUT_PARTIAL;
            W->cut_at_request = r;
            cut_then_redownload();
            sub_end("cut between requests");
        }
    char name[160];
    snprintf(name, sizeof(name), "power cut before each of the %d USB requests of a download, "
             "then a new download", nreq);
    sub_report(name);
}

/* Values a power cut during the invalidation can leave in a commit-word
 * location: the old value with any set of its 1 bits cleared.  None of them
 * may leave anything bootable. */
static uint32_t g_inval_addr, g_inval_old;

static void s_inval_values(void *arg)
{
    (void)arg;
    uint32_t ones = g_inval_old, m = 0;
    long bad = 0, n = 0;
    do {
        m = (m - ones) & ones;
        if (!m)
            break;
        put32(W->flash + g_inval_addr, g_inval_old & ~m);
        n++;
        if (tb_get_config()->start != 0 || oracle_boot_page() != 0)
            bad++;
    } while (1);
    W->out_n = bad;
    W->out_status = n;
}

static void s_block0_only(void *arg)
{
    const struct image *im = arg;
    usb_dnload(0, im->data, PAGE_SIZE);
    poll_until_settled(100000);
}

/* The installed program is made unbootable (0 over its commit word) before
 * page 8 is erased, so an erase of page 8 that is cut short, which leaves
 * most bits as they were (header included), cannot start the old program
 * with page 8 damaged. */
static void test_old_program_invalidated(void)
{
    static const double qs[] = { 0.00005, 0.0005, 0.005, 0.05, 0.3 };
    sub_begin();
    for (int inst = 0; inst < 2; inst++) {
        const char *what = inst ? "page-16 program installed" : "page-8 program installed";
        if (inst)
            setup_page16_installed();
        else
            setup_default();
        make_image(&IMG, 3000);
        session(s_block0_only, &IMG);
        /* the first operations: 0 over the installed program's commit word,
         * then over the other word unless it is blank (page 8 of a page-16
         * program: 0x2094 is), then the erase of page 8 */
        {
            uint32_t c = inst ? APP_BASE : APP_BASE + HDR_OFFSET;
            int k = inst ? 1 : 2;
            CHECK(W->nops > k && W->ops[0].kind == 'P' && W->ops[0].addr == c &&
                  W->ops[0].data == 0 &&
                  (inst || (W->ops[1].kind == 'P' && W->ops[1].addr == APP_BASE &&
                            W->ops[1].data == 0)) &&
                  W->ops[k].kind == 'E' && W->ops[k].page == APP_PAGE,
                  "%s: the download does not start with 0 over the commit word (%#x), then the "
                  "other word if not blank, then the erase of page 8", what, c);
        }
        sub_end(what);
        /* power cut before the first write is done: unchanged, still boots */
        if (inst)
            setup_page16_installed();
        else
            setup_default();
        W->cut_mode = CUT_OLD;
        W->cut_at_op = 0;
        session(s_dfu_util, &IMG);
        check_app_untouched();
        unsigned d = device_boot_page();
        CHECK(d == (VARIANT_BUILD ? 8u : inst ? 16u : 8u),
              "%s: cut before the invalidation took effect: the bootloader would start page %u",
              what, d);
        sub_end(what);
        /* the erase of page 8 cut short, with few bits set: nothing boots */
        for (unsigned qi = 0; qi < sizeof(qs) / sizeof(qs[0]); qi++)
            for (int rep = 0; rep < 8; rep++) {
                if (inst)
                    setup_page16_installed();
                else
                    setup_default();
                W->cut_mode = CUT_BITS;
                W->cut_q = qs[qi];
                W->session = rep * 13;   /* varies the torn bits */
                W->cut_at_op = inst ? 1 : 2;     /* the erase of page 8 */
                session(s_dfu_util, &IMG);
                d = device_boot_page();
                CHECK(d == 0, "%s: erase of page 8 cut (p=%g): the bootloader would start page %u",
                      what, qs[qi], d);
                sub_end(what);
            }
        /* every value a cut during the invalidation write can leave */
        if (inst) {
            setup_page16_installed();
            g_inval_addr = APP_BASE;
        } else {
            setup_default();
            g_inval_addr = APP_BASE + HDR_OFFSET;
        }
        g_inval_old = get32(W->flash + g_inval_addr);
        session(s_inval_values, NULL);
        CHECK(W->out_n == 0, "%s: %d of %d partly cleared values of %#x at %#x leave something bootable",
              what, W->out_n, W->out_status, g_inval_old, g_inval_addr);
        printf("info %s: %d partly cleared values of %#x at %#x tried\n", what, W->out_status,
               g_inval_old, g_inval_addr);
        sub_end(what);
    }
    /* the commit word does not take the write: the download stops before
     * any erase, and the old program is intact and still boots */
    for (int inst = 0; inst < 2; inst++) {
        if (inst)
            setup_page16_installed();
        else
            setup_default();
        W->fail_stuck_addr = inst ? APP_BASE : APP_BASE + HDR_OFFSET;
        make_image(&IMG, 3000);
        session(s_dfu_util, &IMG);
        CHECK(W->out_state == dfuERROR && W->out_status == errPROG,
              "commit word that does not take the invalidation: state %d status %d, expected errPROG",
              W->out_state, W->out_status);
        for (int i = 0; i < W->nops; i++)
            CHECK(W->ops[i].kind != 'E', "an erase was started although the invalidation failed");
        check_app_untouched();
        unsigned d = device_boot_page();
        CHECK(d == (VARIANT_BUILD ? 8u : inst ? 16u : 8u),
              "after a failed invalidation the old program does not boot (page %u)", d);
        sub_end("stuck commit word");
    }
    /* a cut in the first invalidation write of a page-8 program whose stack
     * pointer has many 1 bits (0x20001ff0): whatever that write leaves, the
     * old program is either unchanged or not bootable (the commit word, not
     * the stack pointer, is cleared first) */
    for (int c = 0; c < 40; c++) {
        setup_default();
        put32(W->flash + APP_BASE, 0x20001ff0);
        world_snapshot_original();
        W->cut_mode = CUT_PARTIAL;
        W->cut_program_bits = (uint32_t)rnd() | (c & 1 ? 0 : 0x0ff0);
        W->cut_at_op = c < 20 ? 0 : 1;
        session(s_dfu_util, &IMG);
        bool unchanged = !memcmp(W->flash, W->original, FLASH_SIZE);
        unsigned d = device_boot_page();
        CHECK(d == 0 || unchanged, "cut in invalidation write %d left %#x/%#x: page %u boots changed",
              c < 20 ? 1 : 2, get32(W->flash + APP_BASE + HDR_OFFSET), get32(W->flash + APP_BASE), d);
        sub_end("cut invalidation, SP 0x20001ff0");
    }
    /* the other word (a page-8 program's stack pointer) does not take it:
     * the program is dead already (magic 0); the download goes on */
    setup_default();
    W->fail_stuck_addr = APP_BASE;
    make_image(&IMG, 3000);
    session(s_dfu_util, &IMG);
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET || W->out_state == dfuERROR,
          "stuck stack pointer word: state %d", W->out_state);
    CHECK(get32(W->flash + APP_BASE + HDR_OFFSET) != STRICT_MAGIC || W->out_state != dfuERROR,
          "stuck stack pointer word: the download stopped with the old program still bootable");
    {
        int erases = 0;
        for (int i = 0; i < W->nops; i++)
            erases += W->ops[i].kind == 'E';
        CHECK(erases == (int)APP_BLOCKS, "stuck stack pointer word: %d erases, expected %u",
              erases, APP_BLOCKS);
    }
    sub_end("stuck other word");
    /* a blank 0x2000 is not programmed (an incomplete page-16 download may
     * be in pages 16 and up: a cut write of 0 over a blank word could leave
     * any pattern, the marker included) */
    setup_page16_installed();
    put32(W->flash + APP_BASE, 0xffffffff);
    world_snapshot_original();
    session(s_block0_only, &IMG);
    for (int i = 0; i < W->nops && W->ops[i].kind == 'P'; i++)
        CHECK(W->ops[i].addr != APP_BASE, "a blank word at 0x2000 was programmed");
    sub_end("blank 0x2000");
    /* retry after a cut during the invalidation of a program installed by a
     * download: a third write of the commit word, then a full download */
    setup_device(0, 53, 0);
    make_image(&IMG2, 20000);
    session(s_dfu_util, &IMG2);
    W->cut_mode = CUT_PARTIAL;
    W->cut_at_op = W->nops;       /* the first write of the next download */
    session(s_dfu_util, &IMG);
    CHECK(device_boot_page() == 0, "after a cut invalidation the old program still boots");
    session(s_dfu_util, &IMG);
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "retry after a cut invalidation: state %d",
          W->out_state);
    check_installed(&IMG);
    sub_end("retry after a cut invalidation");
    sub_report("the installed program is made unbootable before page 8 is erased: a cut erase "
               "(bit-level model) or a cut invalidation never starts it damaged");
}

static void s_incomplete(void *arg)
{
    const struct image *im = arg;
    unsigned blocks = (im->len + PAGE_SIZE - 1) / PAGE_SIZE;
    for (unsigned b = 0; b < blocks; b++) {
        size_t n = im->len - b * PAGE_SIZE > PAGE_SIZE ? PAGE_SIZE : im->len - b * PAGE_SIZE;
        usb_dnload(b, im->data + b * PAGE_SIZE, n);
        poll_until_settled(100000);
    }
    if (W->out_n)       /* zero-length, but power is lost before the next GETSTATUS */
        usb_dnload(blocks, NULL, 0);
}

static void test_incomplete(void)
{
    sub_begin();
    for (int kind = 0; kind < 2; kind++)
        for (int zl = 0; zl < 2; zl++) {
            setup_default();
            if (kind)
                make_image16(&IMG, 5 * PAGE_SIZE, 2);
            else
                make_image(&IMG, 12 * PAGE_SIZE);
            W->out_n = zl;
            session(s_incomplete, &IMG);
            check_not_bootable("after a download without completion");
            CHECK(get32(W->flash + (kind ? APP_BASE : APP_BASE + HDR_OFFSET)) == 0xffffffff,
                  "the commit word was written");
            sub_end(kind ? "page 16" : "page 8");
        }
    sub_report("a download that ends before completion leaves nothing bootable");
}

/* ---------------------------------------------------------------------- */
/* Refused downloads                                                        */

static void s_block0_then_poll(void *arg)
{
    const struct image *im = arg;
    bool ok = usb_dnload(0, im->data, im->len > PAGE_SIZE ? PAGE_SIZE : im->len);
    int st = usb_getstatus(NULL);
    if (st == dfuDNBUSY || st == dfuDNLOAD_SYNC)
        st = poll_until_settled(100000);
    W->out_state = ok ? st : dfuERROR;
    W->out_status = last_status();
}

static void test_refused_block0(void)
{
    static const char *names[] = {
        "Toboot V2 header with start 8", "Toboot V2 header with start 17",
        "toboot-strict header with start 16", "toboot-strict header with start 7",
        "toboot-strict header with start 0", "V1 header naming page 8",
        "SP outside RAM", "reset vector in the bootloader", "reset vector past the flash",
        "block 0 shorter than the header",
        "page-16 program with its reset vector below 0x4000",
    };
    sub_begin();
    for (unsigned k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        setup_default();
        make_image(&IMG, 2000);
        uint8_t *d = IMG.data;
        switch (k) {
        /* reset vector above 0x4000 where the case is about a header naming
         * another page, so that only the header rule can refuse it */
        case 0: set_header(d, V2_MAGIC, APP_PAGE, ~0ull, false); put32(d + 4, 0x4141); break;
        case 1: set_header(d, V2_MAGIC, 17, ~0ull, false); put32(d + 4, 0x4541); break;
        case 2: set_header(d, STRICT_MAGIC, 16, 0, false); put32(d + 4, 0x4141); break;
        case 3: set_header(d, STRICT_MAGIC, 7, 0, false); break;
        case 4: set_header(d, STRICT_MAGIC, 0, 0, false); break;
        case 5: memset(d + HDR_OFFSET, 0, HDR_SIZE); put32(d + 0x98, 0x00086fb0);
                put32(d + 4, 0x4141); break;
        case 6: put32(d, 0x10000000); break;
        case 7: put32(d + 4, 0x1001); break;
        case 8: put32(d + 4, 0x10001); break;
        case 9: IMG.len = HDR_OFFSET + HDR_SIZE - 1; break;
        case 10: make_image16(&IMG, 2000, 2); put32(IMG.data + 4, 0x3fff); break;
        }
        session(s_block0_then_poll, &IMG);
        CHECK(W->out_state == dfuERROR && W->out_status == errFILE,
              "%s: state %d status %d, expected dfuERROR/errFILE", names[k],
              W->out_state, W->out_status);
        check_no_flash_ops();
        check_app_untouched();
        sub_end(names[k]);
    }
    sub_report("block 0 that is neither a page-8 nor a page-16 program is refused with errFILE, "
               "nothing erased");
}

static void s_first_block(void *arg)
{
    (void)arg;
    uint8_t buf[PAGE_SIZE];
    memset(buf, 0xff, sizeof(buf));
    bool ok = usb_dnload(W->out_n, buf, sizeof(buf));
    int st = poll_until_settled(100000);
    W->out_state = ok ? st : usb_getstatus(NULL);
    W->out_status = last_status();
}

static void test_first_block_nonzero(void)
{
    static const unsigned blocks[] = { 1, 8, 16, 43, 55, 56, 64, 65535 };
    sub_begin();
    for (unsigned k = 0; k < sizeof(blocks) / sizeof(blocks[0]); k++) {
        setup_default();
        W->out_n = blocks[k];
        session(s_first_block, NULL);
        CHECK(W->out_state == dfuERROR && W->out_status == errADDRESS,
              "first block %u: state %d status %d", blocks[k], W->out_state, W->out_status);
        check_no_flash_ops();
        char what[40];
        snprintf(what, sizeof(what), "block %u", blocks[k]);
        sub_end(what);
    }
    sub_report("a download starting with a block other than 0 is refused, nothing written");
}

static void s_sequence(void *arg)
{
    const unsigned *seq = arg;
    W->out_state = -1;
    for (unsigned i = 1; i <= seq[0]; i++) {
        unsigned b = seq[i];
        if (!usb_dnload(b, IMG.data + (b % APP_BLOCKS) * PAGE_SIZE, PAGE_SIZE)) {
            W->out_state = usb_getstatus(NULL);
            W->out_status = last_status();
            return;
        }
        int st = poll_until_settled(100000);
        if (st != dfuDNLOAD_IDLE) {
            W->out_state = st;
            W->out_status = last_status();
            return;
        }
    }
    W->out_state = usb_dnload(seq[0], NULL, 0) ? 0 : usb_getstatus(NULL);
}

static void test_out_of_sequence(void)
{
    static const unsigned seqs[][6] = {
        { 3, 0, 1, 1 }, { 3, 0, 1, 3 }, { 3, 0, 2, 1 }, { 3, 0, 1, 0 },
        { 4, 0, 1, 2, 65535 }, { 2, 0, 56 },
    };
    sub_begin();
    for (unsigned k = 0; k < sizeof(seqs) / sizeof(seqs[0]); k++) {
        setup_default();
        make_image(&IMG, APP_SIZE);
        session(s_sequence, (void *)seqs[k]);
        CHECK(W->out_state == dfuERROR && W->out_status == errADDRESS,
              "sequence %u: state %d status %d", k, W->out_state, W->out_status);
        check_not_bootable("after a refused sequence");
        /* the next download erases everything again */
        int from = W->nops;
        rng_state = 77 + k;
        make_image(&IMG2, 4000);
        session(s_dfu_util, &IMG2);
        check_full_erase_first(W->session, from);
        check_installed(&IMG2);
        sub_end("sequence");
    }
    sub_report("repeated, skipped, backwards and huge block numbers are refused; "
               "the next download erases all again");
}

static void test_too_long(void)
{
    setup_default();
    make_image(&IMG, APP_SIZE + PAGE_SIZE);
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuERROR && W->out_status == errADDRESS,
          "57-block image: state %d status %d", W->out_state, W->out_status);
    check_not_bootable("after a refused oversized download");
    check_bootloader_untouched();
    report("an image larger than pages 8..63 is refused at block 56, never bootable");
}

/* ---------------------------------------------------------------------- */
/* Interrupted, restarted and repeated downloads                            */

static void s_partial_then(void *arg)
{
    int how = *(int *)arg;
    for (unsigned b = 0; b < 3; b++) {
        usb_dnload(b, IMG.data + b * PAGE_SIZE, PAGE_SIZE);
        poll_until_settled(100000);
    }
    switch (how) {
    case 0: usb_abort(); break;
    case 1: usb_dnload(7, IMG.data, PAGE_SIZE); usb_getstatus(NULL); usb_clrstatus(); break;
    case 2: usb_dnload(3, IMG.data, PAGE_SIZE); usb_getstatus(NULL); usb_abort(); break;
    case 3: usb_clrstatus(); usb_getstatus(NULL); usb_clrstatus(); break;
    }
    W->out_n = W->nops;
    W->out_state = dfu_util_download(IMG2.data, IMG2.len);
}

static void test_restart(void)
{
    static const char *names[] = { "abort", "error + CLRSTATUS", "error + ABORT",
                                   "CLRSTATUS in DNLOAD_IDLE" };
    sub_begin();
    for (int how = 0; how < 4; how++) {
        setup_default();
        make_image(&IMG, 5 * PAGE_SIZE);
        rng_state = 99 + how;
        make_image(&IMG2, 2 * PAGE_SIZE);
        session(s_partial_then, &how);
        CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "%s: second download state %d",
              names[how], W->out_state);
        check_full_erase_first(1, W->out_n);
        check_installed(&IMG2);
        sub_end(names[how]);
    }
    sub_report("a download restarted after abort/error/CLRSTATUS erases all again");
}

static void s_after_complete(void *arg)
{
    (void)arg;
    W->out_state = dfu_util_download(IMG.data, IMG.len);
    int n = W->nops;
    bool a = usb_abort(), c = usb_clrstatus();
    bool d = usb_dnload(0, IMG2.data, PAGE_SIZE);
    poll_until_settled(1000);
    bool z = usb_dnload(1, NULL, 0);
    W->out_n = (a || c || d || z) ? -1 : W->nops - n;
    W->out_status = usb_getstate();
}

static void test_after_complete(void)
{
    setup_default();
    make_image(&IMG, 3000);
    rng_state = 5;
    make_image(&IMG2, 3000);
    session(s_after_complete, NULL);
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "state %d", W->out_state);
    CHECK(W->out_n == 0, "after completion a request was accepted or flash written (%d)", W->out_n);
    CHECK(W->out_status == dfuMANIFEST_WAIT_RESET, "state changed to %d", W->out_status);
    check_installed(&IMG);
    /* next session (after the reset): a new download erases all */
    int from = W->nops;
    session(s_dfu_util, &IMG2);
    check_full_erase_first(W->session, from);
    check_installed(&IMG2);
    report("after a completed download only a reset helps; the next download erases all again");
}

static void s_abort_mid_erase(void *arg)
{
    (void)arg;
    usb_dnload(0, IMG.data, PAGE_SIZE);
    for (int i = 0; i < 60; i++)       /* part of the erase */
        usb_getstatus(NULL);
    usb_abort();
    W->out_n = W->nops;
    W->out_state = dfu_util_download(IMG2.data, IMG2.len);
}

static void test_abort_mid_erase(void)
{
    setup_default();
    make_image(&IMG, 3000);
    rng_state = 6;
    make_image(&IMG2, 4000);
    session(s_abort_mid_erase, NULL);
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "state %d", W->out_state);
    check_full_erase_first(1, W->out_n);
    check_installed(&IMG2);
    report("abort in the middle of the erase; the new download waits for it and erases from page 8");
}

static void s_busy(void *arg)
{
    int how = *(int *)arg;
    usb_dnload(0, IMG.data, PAGE_SIZE);
    if (how == 1)
        usb_getstatus(NULL);
    bool ok = how == 2 ? usb_dnload(1, NULL, 0) : usb_dnload(1, IMG.data + PAGE_SIZE, PAGE_SIZE);
    W->out_state = ok ? -1 : usb_getstatus(NULL);
    W->out_status = last_status();
    poll_until_settled(100000);
}

static void test_dnload_while_busy(void)
{
    sub_begin();
    for (int how = 0; how < 3; how++) {
        setup_default();
        make_image(&IMG, 3000);
        session(s_busy, &how);
        CHECK(W->out_state == dfuERROR && W->out_status == errSTALLEDPKT,
              "case %d: state %d status %d", how, W->out_state, W->out_status);
        check_no_program();
        sub_end("busy");
    }
    sub_report("DNLOAD (data or zero-length) before the erase is done is refused, nothing programmed");
}

static void s_zero_first(void *arg)
{
    (void)arg;
    bool ok = usb_dnload(0, NULL, 0);
    W->out_state = ok ? usb_getstatus(NULL) : usb_getstatus(NULL);
    W->out_status = last_status();
    W->out_n = ok;
}

static void test_zero_length_first(void)
{
    setup_default();
    session(s_zero_first, NULL);
    CHECK(!W->out_n && W->out_state == dfuERROR && W->out_status == errNOTDONE,
          "zero-length DNLOAD in dfuIDLE: accepted %d, state %d status %d",
          W->out_n, W->out_state, W->out_status);
    check_no_flash_ops();
    report("a zero-length DNLOAD without a download is refused (errNOTDONE)");
}

static void s_raw_mixed(void *arg)
{
    (void)arg;
    /* block 0 in packets, then a packet of another transfer, then the rest */
    for (unsigned off = 0; off < 512; off += 64)
        raw_dfu_download(0, PAGE_SIZE, off, 64, IMG.data + off);
    raw_dfu_download(5, PAGE_SIZE, 0, 64, IMG2.data);
    for (unsigned off = 512; off < PAGE_SIZE; off += 64)
        raw_dfu_download(0, PAGE_SIZE, off, 64, IMG.data + off);
    poll_until_settled(100000);
    raw_dfu_download(0, 2000, 1000, 64, IMG.data);    /* past the buffer */
    W->out_state = usb_getstatus(NULL);
    usb_clrstatus();
    W->out_n = dfu_util_download(IMG2.data, IMG2.len);
}

static void test_mixed_packets(void)
{
    setup_default();
    make_image(&IMG, 3000);
    rng_state = 7;
    make_image(&IMG2, 3000);
    session(s_raw_mixed, NULL);
    CHECK(W->out_state == dfuERROR, "packet past the buffer: state %d", W->out_state);
    CHECK(W->out_n == dfuMANIFEST_WAIT_RESET, "final download: state %d", W->out_n);
    check_installed(&IMG2);
    report("interleaved and oversized packets keep the invariants");
}

/* ---------------------------------------------------------------------- */
/* Flash faults, timing                                                     */

static void test_erase_failure(void)
{
    setup_default();
    W->fail_erase_page = 30;
    fill_page(30, 0x33);
    world_snapshot_original();
    W->fail_erase_page = 30;
    make_image(&IMG, 3000);
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuERROR && W->out_status == errCHECK_ERASED,
          "state %d status %d", W->out_state, W->out_status);
    check_no_program();
    check_not_bootable("after a failed erase");
    report("a page that does not read blank after its erase stops the download (errCHECK_ERASED)");
}

static void test_program_failure(void)
{
    setup_default();
    W->fail_program_addr = APP_BASE + PAGE_SIZE + 8;
    make_image(&IMG, 3000);
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuERROR && W->out_status == errVERIFY,
          "state %d status %d", W->out_state, W->out_status);
    check_not_bootable("after a failed program");
    report("a word that does not read back stops the download (errVERIFY), never bootable");
}

static void test_flash_stuck(void)
{
    setup_default();
    W->fail_busy_forever = true;
    make_image(&IMG, 3000);
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuERROR, "flash controller stuck busy: state %d, expected dfuERROR",
          W->out_state);
    report("a flash controller that stays busy ends the download with an error, not a hang");
}

static void test_commit_failure(void)
{
    setup_default();
    make_image(&IMG, 3000);
    session(s_dfu_util, NULL);    /* count the ops */
    int commit_op = W->nops - 1;
    setup_default();
    W->fail_program_addr = APP_BASE + HDR_OFFSET;   /* stores 0 instead of the magic */
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuERROR && W->out_status == errVERIFY,
          "commit word that does not read back: state %d status %d", W->out_state, W->out_status);
    CHECK(W->nops == commit_op + 1, "operations after the failed commit");
    check_not_bootable("after a failed commit");
    report("a commit word that does not read back ends in errVERIFY, nothing bootable");
}

/* Words of 0xFFFFFFFF are not programmed (rule against using up writes);
 * every other word exactly once (oracle I6 checks the rest everywhere). */
static void test_no_all_ones(void)
{
    setup_default();
    make_image(&IMG, APP_SIZE);
    for (unsigned p = 20; p < 56; p++)          /* storage left as 0xFF */
        memset(IMG.data + (p - 8) * PAGE_SIZE, 0xff, PAGE_SIZE);
    for (unsigned i = 0; i < 300; i++)          /* and some scattered words */
        put32(IMG.data + 4 * rnd_below(APP_SIZE / 4), 0xffffffff);
    put32(IMG.data, RAM_END);
    put32(IMG.data + 4, APP_BASE + 0x101);
    set_header(IMG.data, APP_MAGIC, APP_PAGE, 0, false);
    session(s_dfu_util, NULL);
    CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "state %d", W->out_state);
    int expect = 0, got = 0;
    for (size_t i = 0; i < APP_SIZE; i += 4)
        expect += get32(IMG.data + i) != 0xffffffff;
    for (int i = 0; i < W->nops; i++)
        got += W->ops[i].kind == 'P' && W->ops[i].data != 0 ? 1 : 0;
    /* +0: the commit word is the magic (counted in expect); invalidation writes 0 */
    CHECK(got <= expect, "%d words programmed, at most %d expected", got, expect);
    check_installed(&IMG);
    report("words of 0xFFFFFFFF are never programmed (56 KiB image, storage pages blank)");
}

static void s_count_polls(void *arg)
{
    (void)arg;
    usb_dnload(0, IMG.data, PAGE_SIZE);
    int polls = 0, st, maxto = 0;
    do {
        st = usb_getstatus(NULL);
        polls++;
        if (last_poll_timeout() > maxto)
            maxto = last_poll_timeout();
        sim_steps(1);
    } while (st == dfuDNBUSY && polls < 100000);
    W->out_n = polls;
    W->out_state = st;
    W->out_status = maxto;
}

static void test_polling(void)
{
    setup_default();
    make_image(&IMG, 2000);
    session(s_count_polls, NULL);
    int max_e = 0, max_p = 0;
    for (int r = 0; r <= W->request; r++) {
        int e = 0, p = 0;
        for (int i = 0; i < W->nops; i++)
            if (W->ops[i].request == r) {
                e += W->ops[i].kind == 'E';
                p += W->ops[i].kind == 'P';
            }
        if (e > max_e) max_e = e;
        if (p > max_p) max_p = p;
    }
    CHECK(W->out_state == dfuDNLOAD_IDLE, "state %d after the erase", W->out_state);
    CHECK(max_e <= 1, "a single request started %d erases", max_e);
    printf("info the erase of 56 pages took %d GETSTATUS requests (bwPollTimeout %d ms); "
           "at most %d erase(s) started per request\n", W->out_n, W->out_status, max_e);
    report("the erase is stepped: at most one page erase is started per request");
}

/* ---------------------------------------------------------------------- */
/* Updater images from `make release`                                       */

static bool load_file(const char *env, struct image *im)
{
    const char *path = getenv(env);
    if (!path || !*path)
        return false;
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    im->len = fread(im->data, 1, sizeof(im->data), f);
    fclose(f);
    return im->len > 0;
}

static void test_updaters(void)
{
    static const char *envs[] = { "TOBOOT_BOOSTED", "TOBOOT_UPSTREAM_BOOSTED" };
    static const char *names[] = {
        "this release's updater is accepted as a page-16 program and would be started",
        "upstream Toboot's prebuilt updater (going back) is accepted as a page-16 program and would be started",
    };
    for (int k = 0; k < 2; k++) {
        if (!load_file(envs[k], &IMG)) {
            /* counted, so the total does not depend on what is present */
            tests_run++;
            tests_skipped++;
            printf("skip %s  (%s not set or not readable%s)\n", names[k], envs[k],
                   k ? "; needs a clone of upstream next to this repository"
                     : "; run `make release`");
            continue;
        }
        setup_default();
        session(s_dfu_util, &IMG);
        CHECK(W->out_state == dfuMANIFEST_WAIT_RESET, "state %d", W->out_state);
        check_full_erase_first(1, 0);
        check_installed_at(&IMG, 16);
        report(names[k]);
    }
}

/* What this bootloader does with an image of the other kind: for the
 * current sources a Toboot application; for the variants an image built
 * for toboot-strict.2 (linked at 0x2000, toboot-strict magic). */
static void s_info(void *arg)
{
    (void)arg;
    W->out_state = dfu_util_download(IMG.data, IMG.len);
    W->out_status = last_status();
}


static void info_foreign_image(void)
{
    if (!VARIANT_BUILD)
        return;
    setup_device(0, NUM_PAGES, 0);    /* empty application area */
    make_image(&IMG, APP_SIZE);       /* a full-size image, as tomu-fido2's */
    set_header(IMG.data, STRICT_MAGIC, APP_PAGE, ~0ull << 53, false);
    session(s_info, NULL);
    int st = W->out_state, status = W->out_status;
    uint64_t written = 0;
    for (int i = 0; i < W->nops; i++)
        if (W->ops[i].kind == 'P')
            written |= 1ull << W->ops[i].page;
    session(s_config, NULL);
    unsigned start = W->out_n;
    uint32_t sp = get32(W->flash + start * PAGE_SIZE), entry = get32(W->flash + start * PAGE_SIZE + 4);
    /* upstream main.c: SP in RAM, entry in [__bl_end__ = 0x2000, 0x10000) */
    bool boots = sp >= RAM_START && sp <= RAM_END && entry >= 0x2000 && entry < FLASH_SIZE;
    unsigned ep = entry / PAGE_SIZE;
    bool ep_blank = true;
    for (unsigned i = 0; i < PAGE_SIZE && ep < NUM_PAGES; i++)
        ep_blank &= W->flash[ep * PAGE_SIZE + i] == 0xff;
    printf("info %s image given to this bootloader: final state %d status %d; pages written %#llx; "
           "after reset it reads its config at page %u: SP %#x entry %#x -> %s",
           "a toboot-strict.2 page-8", st, status,
           (unsigned long long)written, start, sp, entry,
           boots ? "vectors pass the sanity check, it jumps" : "vectors fail the sanity check, stays");
    if (boots)
        printf(" into page %u, which is %s", ep, ep_blank ? "erased" : "not erased");
    printf("\n");
    world_reset();
}

/* Going back: the state the page-8 updater leaves after it has written a
 * bootloader into pages 0..7 and erased its own first page (page 8), with
 * the rest of the updater (pages 9..) still in flash.  Then the bootloader
 * now installed (for the variant builds: upstream's / v1's logic) is asked
 * what it boots, and an old-style Toboot application is installed. */
static void info_after_going_back(void)
{
    if (!VARIANT_BUILD)
        return;
    setup_device(0, NUM_PAGES, 0);
    memset(W->flash + APP_BASE, 0xff, APP_SIZE);
    rnd_fill(W->flash + APP_BASE + PAGE_SIZE, 5 * PAGE_SIZE);   /* updater remains, pages 9..13 */
    world_snapshot_original();
    session(s_config, NULL);
    unsigned start = W->out_n;
    uint32_t sp = get32(W->flash + start * PAGE_SIZE), entry = get32(W->flash + start * PAGE_SIZE + 4);
    bool boots = sp >= RAM_START && sp <= RAM_END && entry >= 0x2000 && entry < FLASH_SIZE;
    /* an old application for Toboot, linked at 0x4000 */
    make_image(&IMG, 5000);
    set_header(IMG.data, V2_MAGIC, 16, 0, false);
    put32(IMG.data + 4, 0x4101);
    session(s_info, NULL);
    int st = W->out_state;
    session(s_config, NULL);
    unsigned start2 = W->out_n;
    bool at16 = !memcmp(W->flash + 16 * PAGE_SIZE + 8, IMG.data + 8, 100);
    printf("info after going back: config page %u, SP %#x entry %#x -> %s; then a Toboot "
           "application for 0x4000: state %d, %s, config page %u\n",
           start, sp, entry, boots ? "would jump" : "stays in the bootloader",
           st, at16 ? "written at page 16" : "NOT at page 16", start2);
    world_reset();
}

/* ---------------------------------------------------------------------- */
/* Randomised request sequences                                             */

static uint64_t g_session_seed;

static void random_image(struct image *im)
{
    if (rnd_below(3) == 0) {
        make_image16(im, 1 + rnd_below(rnd_below(4) ? 6000 : APP_SIZE), rnd_below(3));
        return;
    }
    make_image(im, 1 + rnd_below(rnd_below(4) ? 6000 : APP_SIZE + 2000));
    switch (rnd_below(8)) {
    case 0: set_header(im->data, OTHER_MAGIC, APP_PAGE, rnd(), false); break;
    case 1: set_header(im->data, APP_MAGIC, rnd_below(64), rnd(), false); break;
    case 2: put32(im->data + 4, rnd()); break;
    default: break;
    }
}

static void s_random(void *arg)
{
    (void)arg;
    rng_state = g_session_seed;
    struct image *im = &IMG;
    uint8_t buf[1100];
    unsigned next = 0;
    random_image(im);
    int steps = 50 + rnd_below(400);
    for (int i = 0; i < steps; i++) {
        unsigned r = rnd_below(100);
        if (r < 30) {
            unsigned b = next;
            size_t off = (size_t)b * PAGE_SIZE;
            unsigned len = off < im->len ? (im->len - off > PAGE_SIZE ? PAGE_SIZE : im->len - off) : 1 + rnd_below(PAGE_SIZE);
            if (off >= im->len)
                rnd_fill(buf, len);
            if (usb_dnload(b, off < im->len ? im->data + off : buf, len))
                next++;
            else
                next = 0;
        } else if (r < 36) {
            random_image(im);
            next = usb_dnload(0, im->data, im->len > PAGE_SIZE ? PAGE_SIZE : im->len) ? 1 : 0;
        } else if (r < 42) {
            unsigned b = rnd_below(2) ? rnd_below(70) : rnd_below(65536);
            rnd_fill(buf, PAGE_SIZE);
            usb_dnload(b, buf, PAGE_SIZE);
        } else if (r < 46) {
            unsigned len = rnd_below(2) ? rnd_below(1100) : 1 + rnd_below(3);
            rnd_fill(buf, len);
            usb_dnload(next, buf, len);
        } else if (r < 51) {
            usb_dnload(rnd_below(60), NULL, 0);
        } else if (r < 70) {
            usb_getstatus(NULL);
        } else if (r < 74) {
            sim_steps(rnd_below(20));
        } else if (r < 78) {
            usb_abort();
            next = 0;
        } else if (r < 81) {
            usb_clrstatus();
            next = 0;
        } else if (r < 83) {
            usb_getstate();
        } else if (r < 88) {
            unsigned bl = rnd_below(1100), off = rnd_below(1100), pl = rnd_below(65);
            rnd_fill(buf, sizeof(buf));
            raw_dfu_download(rnd_below(4) ? next : rnd_below(70), bl, off, pl, buf);
        } else if (r < 94) {
            poll_until_settled(rnd_below(200));
        } else if (r < 98) {
            dfu_util_download(im->data, im->len);
            next = 0;
        } else {
            return;   /* power cut */
        }
    }
}

static void test_random(unsigned iters, uint64_t seed)
{
    int bad_iters = 0;
    sub_begin();
    long n_erase = 0, n_program = 0, n_block_ok = 0, n_complete = 0, n_cut = 0, n_boot = 0;
    const char *only = getenv("TOBOOT_TEST_ONLY_SEED");   /* debugging: one iteration */
    rng_state = seed;
    for (unsigned it = 0; it < iters; it++) {
        uint64_t iter_seed = only ? strtoull(only, NULL, 0) : rnd();
        if (only && it)
            break;
        rng_state = iter_seed;
        if (rnd_below(4))
            setup_device(1 + rnd_below(20), 21 + rnd_below(43), rnd());
        else
            setup_device(0, APP_PAGE + rnd_below(56), 0);
        int sessions = 1 + rnd_below(4);
        for (int s = 0; s < sessions; s++) {
            g_session_seed = rnd() | 1;
            W->cut_mode = (enum cut_mode)rnd_below(3);
            if (rnd_below(3) == 0)
                W->cut_at_op = W->nops + rnd_below(400);
            uint64_t saved = rng_state;
            session(s_random, NULL);
            rng_state = saved;
            check_bootloader_untouched();
        }
        n_erase += W->n_erase;
        n_program += W->n_program;
        n_block_ok += W->n_block_ok;
        n_complete += W->n_complete;
        n_cut += W->n_cut;
        n_boot += oracle_boot_page() && memcmp(W->flash + APP_BASE, W->original + APP_BASE, APP_SIZE);
        sub_end("random iteration");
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
    printf("      (%ld blocks accepted, %ld zero-length DNLOADs accepted after a download, "
           "%ld page erases, %ld words programmed, %ld power cuts at a flash operation or "
           "request; %ld devices end with a newly installed bootable image)\n",
           n_block_ok, n_complete, n_erase, n_program, n_cut, n_boot);
    if (bad_iters)
        failure("%d of %u random iterations broke an invariant", bad_iters, iters);
    char name[120];
    snprintf(name, sizeof(name), "randomised request sequences (%u iterations, seed %#llx)",
             iters, (unsigned long long)seed);
    report(name);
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
    test_normal();
    test_order();
    test_kinds();
    test_page16_inside_page8_image();
    test_boot_rules();
    test_commit_cut();
    test_erases_whatever_installed();
    test_only_block0();
    test_unaligned_final();
    test_power_cut_every_op();
    test_power_cut_every_request();
    test_old_program_invalidated();
    test_incomplete();
    test_refused_block0();
    test_first_block_nonzero();
    test_out_of_sequence();
    test_too_long();
    test_restart();
    test_after_complete();
    test_abort_mid_erase();
    test_dnload_while_busy();
    test_zero_length_first();
    test_mixed_packets();
    test_erase_failure();
    test_program_failure();
    test_commit_failure();
    test_flash_stuck();
    test_no_all_ones();
    test_polling();
    test_updaters();
    info_foreign_image();
    info_after_going_back();
    test_random(iters, seed);

    printf("\n%d tests, %d passed, %d failed, %d skipped\n", tests_run,
           tests_run - tests_failed - tests_skipped, tests_failed, tests_skipped);
    return tests_failed ? 1 : 0;
}
