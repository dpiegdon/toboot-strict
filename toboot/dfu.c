/*
 * Fadecandy DFU Bootloader
 * 
 * Copyright (c) 2013 Micah Elizabeth Scott
 * Copyright (C) 2026 David Piegdon <dgit@piegdon.de> (changes for
 * toboot-strict, see CHANGELOG.md)
 * 
 * Permission is hereby granted, free of charge, to any person obtaining a copy of
 * this software and associated documentation files (the "Software"), to deal in
 * the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
 * the Software, and to permit persons to whom the Software is furnished to do so,
 * subject to the following conditions:
 * 
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 * 
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
 * FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
 * COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
 * IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
 * CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <stdbool.h>
#include "toboot-api.h"
#include "toboot-internal.h"
#include "mcu.h"
#include "usb_dev.h"
#include "dfu.h"

/*
 * Download rules of toboot-strict (API.md is the specification):
 *
 *  - Block 0 decides the kind of program (tb_image_page()): a toboot-strict
 *    header with start 8 is loaded at page 8; a Toboot V2 header with start
 *    16, a V1 header naming page 16, or no header, at page 16.  Anything
 *    else, or vectors that would not boot, is refused (errFILE) before
 *    anything is erased.  Block N belongs to page (8 or 16) + N.
 *  - Accepting block 0 starts the erase of the whole application area,
 *    pages 8 to 63, page 8 first: one page per DFU_GETSTATUS, each checked
 *    blank afterwards.  The device reports dfuDNBUSY until the last page is
 *    erased, so no block can be programmed before.  Right before the erase
 *    of page 8, the installed program is made unbootable by programming 0
 *    over its commit word (see invalidate()): an erase cut short by a power
 *    loss only sets some bits, which can leave a damaged page 8 whose header
 *    still checks out.  To turn the 0 back into the magic or the marker it
 *    would have to set exactly the 14 bits of the pattern and none of the
 *    other 18 (see the README for how unlikely that is).
 *  - Blocks 0, 1, 2, ... are programmed (and read back) at the DFU_GETSTATUS
 *    after their DFU_DNLOAD, into pages known to be blank.  The one
 *    exception is the "commit word", which no block writes: for a page-8
 *    program the magic of its header (0x2094), for a page-16 program
 *    TB_PAGE16_MARKER at 0x2000 (a word no block of it covers).  Without it
 *    nothing in flash is bootable (tb_get_config()), and a partly written
 *    commit word (some bits still 1) is not the value either.
 *  - A zero-length DFU_DNLOAD in dfuDNLOAD_IDLE completes the download; the
 *    next DFU_GETSTATUS writes the commit word.
 *  - Anything else ends the download (error, DFU_ABORT, DFU_CLRSTATUS); the
 *    erase state is lost with it, as with a reset, and the next download
 *    starts again with block 0 and erases everything again.
 *
 * Flash is only ever written from dfu_getstatus(), synchronously, except
 * that a page erase is only started there.  On the device the USB interrupt
 * handler runs from flash, so after starting an erase it stalls until the
 * erase is done (about 20 ms) before the answer goes out: each erase step
 * is one DFU_GETSTATUS of about 21 ms, and the "still busy" branch below
 * matters only in the host tests.  Words whose value is 0xFFFFFFFF are never
 * programmed (see program()).
 */

// Flash is mapped at address 0; the host tests map it elsewhere (toboot.c).
#ifndef TB_FLASH_ADDR
#define TB_FLASH_ADDR(offset) (offset)
#endif
#define FLASH_WORD(addr) (*(volatile const uint32_t *)TB_FLASH_ADDR(addr))

static dfu_state_t dfu_state = dfuIDLE;
static dfu_status_t dfu_status = OK;
static unsigned dfu_poll_timeout = 1;

// Block number the next DFU_DNLOAD must carry; 0 when no download is in
// progress.
static unsigned next_block;
// Next application page to erase; 0 when no erase is pending.
static unsigned erase_page;
// Page whose erase was started and has not been checked yet; 0 if none.
static unsigned erasing;
// Length in bytes of the received block waiting to be programmed (block
// next_block - 1, in dfu_buffer); 0 if none.
static unsigned pending_len;

// Page of block 0 (8 or 16), and the commit word of the current download
// and its address.
static unsigned base_page;
static uint32_t commit_word;
static uint32_t commit_address;

static uint32_t dfu_buffer[DFU_TRANSFER_SIZE/4];

// Leave the download (if any) and go to the given state.
static void end_download(dfu_state_t new_state, dfu_status_t new_status) {
    next_block = 0;
    erase_page = 0;
    erasing = 0;
    pending_len = 0;
    dfu_state = new_state;
    dfu_status = new_status;
}

// Once the commit word is written the download can no longer be undone;
// until the reset, every request but GETSTATUS/GETSTATE is refused.
static bool committed(void) {
    return dfu_state == dfuMANIFEST || dfu_state == dfuMANIFEST_WAIT_RESET;
}

void *memcpy(void *dst, const void *src, size_t cnt) {
    uint8_t *dst8 = dst;
    const uint8_t *src8 = src;
    while (cnt > 0) {
        cnt--;
        *(dst8++) = *(src8++);
    }
    return dst;
}

// Wait until the flash controller has finished a word write; false if it is
// still busy long after any word write would be done (a word takes tens of
// microseconds; 20000 polls take about 1 to 10 ms at 21 MHz).  The watchdog
// is not refreshed here: WDOG->CMD must not be written again before its
// previous write has been synchronised (about 3 ms), and the longest stretch
// without a refresh is far shorter than its period (see main.c).
static bool msc_wait(void) {
    unsigned n = 20000;
    while (MSC->STATUS & MSC_STATUS_BUSY)
        if (!--n)
            return false;
    return true;
}

// Program `words` words from `src` at `address`, except the word at `skip`
// (the commit word), and read them back.  Words of value 0xFFFFFFFF are not
// programmed: the page has been checked blank after its erase, and
// programming the erased value could only use up one of the two writes a
// flash word may get between erases; their read-back is a blank check.
static bool program(uint32_t address, const uint32_t *src, unsigned words, uint32_t skip) {
    for (; words--; address += 4, src++) {
        if (address == skip)
            continue;
        if (*src != 0xffffffff) {
            if (!msc_wait())
                return false;
            MSC->ADDRB = address;
            MSC->WRITECMD = MSC_WRITECMD_LADDRIM;
            MSC->WDATA = *src;
            MSC->WRITECMD = MSC_WRITECMD_WRITEONCE;
            if (!msc_wait())
                return false;
        }
        if (FLASH_WORD(address) != *src)
            return false;
    }
    return true;
}

// Make whatever is installed unbootable before page 8 is erased, by
// programming 0 over its commit word: the marker at 0x2000 if it is there,
// else the magic at 0x2094.  The commit word goes first: clearing a page-8
// program's stack pointer (also at 0x2000) first could, if cut short, leave
// a different stack pointer under an intact header.  Then the other word.
// Words that read 0 (an earlier attempt) or 0xFFFFFFFF (nothing there; an
// erase only sets bits) are left alone, so no word gets more than a third
// write here.  The download stops, before anything is erased, if the
// commit word still reads exactly as before (the write did not take; the
// program is intact) or the flash controller stays busy.  Once the commit word has changed, the program cannot
// start any more, and a failure on the other word changes nothing.
static bool invalidate(void) {
    static const uint32_t zero = 0;
    uint32_t first = FLASH_WORD(TB_APP_START) == TB_PAGE16_MARKER ?
                     TB_APP_START : TB_APP_START + TB_HEADER_OFFSET;
    uint32_t second = first == TB_APP_START ? TB_APP_START + TB_HEADER_OFFSET : TB_APP_START;
    uint32_t old = FLASH_WORD(first);

    if (old != 0 && old != 0xffffffff &&
        !program(first, &zero, 1, 0) && FLASH_WORD(first) == old)
        return false;
    old = FLASH_WORD(second);
    if (old != 0 && old != 0xffffffff)
        program(second, &zero, 1, 0);
    // A flash controller still busy after all that is broken: no erase.
    return !(MSC->STATUS & MSC_STATUS_BUSY);
}

static bool page_blank(unsigned page) {
    uint32_t a;
    for (a = page * TB_PAGE_SIZE; a < (page + 1) * TB_PAGE_SIZE; a += 4)
        if (FLASH_WORD(a) != 0xffffffff)
            return false;
    return true;
}

void dfu_init(void)
{
    // Ensure the clocks for the memory are enabled
    CMU->OSCENCMD = CMU_OSCENCMD_AUXHFRCOEN;
    while (!(CMU->STATUS & CMU_STATUS_AUXHFRCORDY))
        ;

    // Unlock the MSC
    MSC->LOCK = MSC_UNLOCK_CODE;

    // Enable writing to flash
    MSC->WRITECTRL |= MSC_WRITECTRL_WREN;
}

uint8_t dfu_getstate(void)
{
    return dfu_state;
}

bool dfu_download(unsigned blockNum, unsigned blockLength,
    unsigned packetOffset, unsigned packetLength, const uint8_t *data)
{
    if (committed())
        return false;

    if (packetOffset + packetLength > DFU_TRANSFER_SIZE ||
        packetOffset + packetLength > blockLength) {
        // Overflow!
        end_download(dfuERROR, errADDRESS);
        return false;
    }

    // Data is only accepted when the previous block has been dealt with.
    if (dfu_state != dfuIDLE && dfu_state != dfuDNLOAD_IDLE) {
        end_download(dfuERROR, errSTALLEDPKT);
        return false;
    }

    // Store more data...
    memcpy(((uint8_t *)dfu_buffer) + packetOffset, data, packetLength);

    if (packetOffset + packetLength != blockLength) {
        // Still waiting for more data.
        return true;
    }

    if (!blockLength) {
        // End of download.  dfuDNLOAD_IDLE means: block 0 was accepted, the
        // whole application area has been erased and every later block has
        // been programmed.
        if (dfu_state != dfuDNLOAD_IDLE) {
            end_download(dfuERROR, errNOTDONE);
            return false;
        }
        next_block = 0;
        dfu_state = dfuMANIFEST_SYNC;
        return true;
    }

    // Blocks are numbered 0, 1, 2, ...
    if (blockNum != next_block) {
        end_download(dfuERROR, errADDRESS);
        return false;
    }

    // Block 0 must contain the vectors and the whole header area.
    if (blockNum == 0 &&
        blockLength < TB_HEADER_OFFSET + sizeof(struct toboot_configuration)) {
        end_download(dfuERROR, errFILE);
        return false;
    }

    // Pad a trailing partial word with the erased value so that it is
    // programmed as well.
    while (blockLength & 3)
        ((uint8_t *)dfu_buffer)[blockLength++] = 0xff;

    if (blockNum == 0) {
        // Headers are signed here (their hash field is not trusted from the
        // host); then the kind of program decides where it goes.
        struct toboot_configuration *cfg =
            (struct toboot_configuration *)&dfu_buffer[TB_HEADER_OFFSET / 4];
        if (cfg->magic == TOBOOT_STRICT_MAGIC || cfg->magic == TOBOOT_V2_MAGIC)
            tb_sign_config(cfg);
        base_page = tb_image_page(dfu_buffer);
        if (!base_page) {
            end_download(dfuERROR, errFILE);
            return false;
        }
        if (base_page == TB_APP_PAGE) {
            commit_word = TOBOOT_STRICT_MAGIC;
            commit_address = TB_APP_START + TB_HEADER_OFFSET;
        } else {
            commit_word = TB_PAGE16_MARKER;
            commit_address = TB_APP_START;
        }
        erase_page = TB_APP_PAGE;
        erasing = 0;
    }

    // ... and must fit into the flash.
    if (base_page + blockNum >= TB_FLASH_PAGES) {
        end_download(dfuERROR, errADDRESS);
        return false;
    }

    pending_len = blockLength;
    next_block = blockNum + 1;
    dfu_state = dfuDNLOAD_SYNC;
    dfu_status = OK;
    return true;
}

bool dfu_getstatus(uint8_t status[8])
{
    switch (dfu_state) {

        case dfuDNLOAD_SYNC:
        case dfuDNBUSY:
            dfu_state = dfuDNBUSY;
            dfu_poll_timeout = 1;
            if (MSC->STATUS & MSC_STATUS_BUSY)
                break;      // a page erase is still running (host tests only)
            if (erasing) {
                if (!page_blank(erasing)) {
                    end_download(dfuERROR, errCHECK_ERASED);
                    break;
                }
                erasing = 0;
            }
            if (erase_page) {
                if (erase_page == TB_APP_PAGE && !invalidate()) {
                    end_download(dfuERROR, errPROG);
                    break;
                }
                erasing = erase_page;
                erase_page = (erase_page + 1) % TB_FLASH_PAGES;
                MSC->ADDRB = erasing * TB_PAGE_SIZE;
                MSC->WRITECMD = MSC_WRITECMD_LADDRIM;
                MSC->WRITECMD = MSC_WRITECMD_ERASEPAGE;
                break;
            }
            if (pending_len) {
                // Everything but the commit word (see above).
                unsigned words = pending_len / 4;
                pending_len = 0;
                if (!program((base_page + next_block - 1) * TB_PAGE_SIZE, dfu_buffer, words,
                             commit_address)) {
                    end_download(dfuERROR, errVERIFY);
                    break;
                }
            }
            dfu_state = dfuDNLOAD_IDLE;
            break;

        case dfuMANIFEST_SYNC:
            // The download is complete: write the commit word.
            if (!program(commit_address, &commit_word, 1, 0)) {
                end_download(dfuERROR, errVERIFY);
                break;
            }
            // Let the DFU tool leave us alone until the reset.
            dfu_state = dfuMANIFEST;
            dfu_poll_timeout = 10;
            break;

        case dfuMANIFEST:
            // Perform the reboot (updater() lets the watchdog reset us)
            dfu_state = dfuMANIFEST_WAIT_RESET;
            dfu_poll_timeout = 1000;
            break;

        default:
            break;
    }

    status[0] = dfu_status;
    status[1] = dfu_poll_timeout;
    status[2] = dfu_poll_timeout >> 8;
    status[3] = dfu_poll_timeout >> 16;
    status[4] = dfu_state;
    status[5] = 0;  // iString

    return true;
}

bool dfu_clrstatus(void)
{
    if (committed())
        return false;

    if (dfu_state == dfuERROR) {
        // Clear an error
        end_download(dfuIDLE, OK);
        return true;
    }

    // Unexpected request
    end_download(dfuERROR, errSTALLEDPKT);
    return false;
}

bool dfu_abort(void)
{
    if (committed())
        return false;

    end_download(dfuIDLE, OK);
    return true;
}
