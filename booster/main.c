// Modified 2026 for toboot-strict by David Piegdon <dgit@piegdon.de>:
// rewrites all eight bootloader pages, writes only the payload and checks
// its size and vectors first.
// See CHANGELOG.md.

#include "booster.h"

#include "../toboot/mcu.h"
#include "../toboot/toboot-api.h"

// Defined in the linker
extern struct booster_data booster_data;

// Configure Toboot by identifying this as a V2 header.
// Place the header at page 16, to maintain compatibility with
// the serial bootloader and legacy programs.  (toboot-strict: upstream
// Toboot, toboot-strict.1 and toboot-strict.2 and later all install a
// program with this header at page 16, so the same updater works on all.)

// Pages 0..7 belong to toboot-strict; all of them are rewritten.
#define BOOTLOADER_AREA 0x2000

__attribute__((used, section(".toboot_header"))) struct toboot_configuration toboot_configuration = {
    .magic = TOBOOT_V2_MAGIC,
    .start = 16,
    .config = TOBOOT_CONFIG_FLAG_ENABLE_IRQ,
};

__attribute__((section(".toboot_runtime"))) extern struct toboot_runtime toboot_runtime;

// Returns whether the flash controller is busy
static bool ftfl_busy()
{
    return (MSC->STATUS & MSC_STATUS_BUSY);
}

// Wait for the flash memory controller to finish any pending operation.
static void ftfl_busy_wait()
{
    while (ftfl_busy())
        ;
}

// Erase the sector that contains the specified address.
static void ftfl_begin_erase_sector(uint32_t address)
{
    // Erase the page at the specified address.
    MSC->WRITECTRL |= MSC_WRITECTRL_WREN;

    ftfl_busy_wait();
    MSC->ADDRB = address;
    MSC->WRITECMD = MSC_WRITECMD_LADDRIM;
    MSC->WRITECMD = MSC_WRITECMD_ERASEPAGE;
}

// Program the specified word at the given address.
// Assumes the page has already been erased.
void ftfl_begin_program_word(uint32_t address, uint32_t value)
{
    // Write the buffer word to the currently selected address.
    // Note that after this is done, the address is incremented by 4.
    ftfl_busy_wait();
    MSC->ADDRB = address;

    ftfl_busy_wait();
    MSC->WRITECTRL |= MSC_WRITECTRL_WREN;
    MSC->WDATA = value;
    MSC->WRITECMD = MSC_WRITECMD_WRITEONCE;
}

uint32_t bytes_left;
uint32_t target_addr;
uint32_t *current_ptr;
uint32_t page_offset;

// Erase the page holding our own header, which will prevent us from
// overwriting Toboot again, and reboot into the bootloader.
// Note (toboot-strict): the booster has no start-up code that copies .data
// to RAM; the compiler inlines this function into Reset_Handler, so it runs
// from flash, from the page it erases.  After the erase the CPU fetches
// erased flash, faults and locks up, and the lock-up resets the chip (the
// EFM32HG default).  The boot token set below survives in RAM and the
// bootloader starts.  This is upstream's behaviour and has worked on
// hardware.  toboot-strict would also stay in the bootloader without the
// token, because the program at page 16 is then erased.
__attribute__((section(".data"), noreturn)) static void finish_flashing(void)
{
    uint32_t vector_addr = (uint32_t)&toboot_configuration;

    // Jump back into the bootloader when we reboot
    toboot_runtime.magic = TOBOOT_FORCE_ENTRY_MAGIC;

    while (MSC->STATUS & MSC_STATUS_BUSY)
        ;

    MSC->WRITECTRL |= MSC_WRITECTRL_WREN;
    MSC->ADDRB = vector_addr;
    MSC->WRITECMD = MSC_WRITECMD_LADDRIM;
    MSC->WRITECMD = MSC_WRITECMD_ERASEPAGE;

    while (MSC->STATUS & MSC_STATUS_BUSY)
        ;

    NVIC_SystemReset();
    while (1);
}

void Reset_Handler(void)
{
    // The payload must fill at least one page and fit into the bootloader
    // area; anything else is not a bootloader and must not be written.
    if (booster_data.payload_size < 1024 || booster_data.payload_size > BOOTLOADER_AREA)
    {
        NVIC_SystemReset();
    }

    // The payload must look like a bootloader for this chip: an initial
    // stack pointer in RAM and a reset vector inside the payload itself.
    // (A check against mistakes, not against a malicious image: anything
    // the bootloader accepts runs with full access to the flash anyway.)
    if (booster_data.payload[0] <= 0x20000000 || booster_data.payload[0] > 0x20002000 ||
        booster_data.payload[1] >= booster_data.payload_size)
    {
        NVIC_SystemReset();
    }

    // Ensure the hash matches what's expected.
    if (XXH32(booster_data.payload, booster_data.payload_size, BOOSTER_SEED) != booster_data.xxhash)
    {
        NVIC_SystemReset();
    }

    // Disable the watchdog timer.  (toboot-strict: rewriting pages 0 to 7
    // takes longer than the watchdog period, so this must have taken effect
    // before the first erase.  WDOG_SYNCBUSY cannot tell: clearing EN resets
    // the watchdog module and halts the synchronisation in progress
    // (reference manual, "WDOG - Register access"), so the busy flag may
    // stay set for ever.  Instead, stay here for several watchdog periods
    // (65 cycles of the ULFRCO, at most about 100 ms): a watchdog that is
    // still running resets the chip now, before anything is erased; the
    // bootloader counts the failed start, and after three it stays in DFU
    // mode.)
    CMU->HFCORECLKEN0 |= CMU_HFCORECLKEN0_LE;
    if (WDOG->CTRL & WDOG_CTRL_EN)
    {
        // A write to CTRL still being synchronised must finish first.  If
        // it never does, the running watchdog ends the wait.
        while (WDOG->SYNCBUSY & WDOG_SYNCBUSY_CTRL)
            ;
        WDOG->CTRL = 0;
    }
    // At least 4 CPU cycles per round: 0.5 s or more at 14 MHz, 0.25 s at
    // the fastest HFRCO band.
    for (page_offset = 0; page_offset < 1750000; page_offset++)
        if (WDOG->CTRL & WDOG_CTRL_EN)
            NVIC_SystemReset();

    // Reset the boot counter, to prevent boot loops
    toboot_runtime.boot_count = 0;

    // Ensure interrupts are disabled, because this updater runs without them.
    __disable_irq();

    // Enable flash memory clocks
    CMU->OSCENCMD = CMU_OSCENCMD_AUXHFRCOEN;
    while (!(CMU->STATUS & CMU_STATUS_AUXHFRCORDY))
        ;

    // Unlock the flash controller
    MSC->LOCK = MSC_UNLOCK_CODE;

    bytes_left = booster_data.payload_size;
    target_addr = 0;
    current_ptr = &booster_data.payload[0];

    // Erase every bootloader page, also those after the payload, so that
    // nothing a previous program left there survives; program the payload
    // (and nothing after it).
    for (target_addr = 0; target_addr < BOOTLOADER_AREA; target_addr += 1024)
    {
        ftfl_begin_erase_sector(target_addr);

        for (page_offset = 0; page_offset < 1024 && bytes_left; page_offset += 4)
        {
            ftfl_begin_program_word(target_addr + page_offset, *current_ptr++);
            bytes_left = bytes_left > 4 ? bytes_left - 4 : 0;
        }
    }

    finish_flashing();
}

void NMI_Handler(void)
{
    asm("bkpt #1");
    while (1)
        ;
}
void HardFault_Handler(void)
{
    asm("bkpt #2");
    while (1)
        ;
}

// The location of the stack, defined by the linker
extern uint32_t __stack;
__attribute__((used, section(".vectors"))) void *__vectors[] = {
    &__stack,
    Reset_Handler,
    NMI_Handler,
    HardFault_Handler,
};
