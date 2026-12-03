/* Modified 2026 for toboot-strict by David Piegdon <dgit@piegdon.de>:
 * all unused RAM is cleared at reset; vector table alignment.  See
 * CHANGELOG.md. */

#include <stdint.h>
#include "mcu.h"

/* Values exported by the linker */
extern uint32_t _eflash;
extern uint32_t _sdtext;
extern uint32_t _edtext;
extern uint32_t _sbss;
extern uint32_t _ebss;
extern uint32_t __main_stack_end__;

/* Pointer to the Cortex vector table (located at offset 0) */
extern uint32_t *_vectors;

/* A place for the vector table to live while in RAM.  (toboot-strict: the
   Cortex-M0+ needs VTOR aligned to the table size rounded up to a power of
   two: 37 entries on the EFM32HG, 64 reserved here = 256 bytes.  Upstream
   aligned it to 1024, which wasted up to 1 KiB of the stack.) */
static uint32_t ram_vectors[64] __attribute__ ((aligned (256)));

__attribute__ ((section(".startup")))
void memcpy32(uint32_t *src, uint32_t *dest, uint32_t count) {
  count /= sizeof(*src);
  while (count--)
    *dest++ = *src++;
}

__attribute__ ((section(".startup")))
static void init_crt(void) {

  /* Relocate data and text sections to RAM */
  memcpy32(&_eflash, &_sdtext, (uint32_t)&_edtext - (uint32_t)&_sdtext);

  /* Clear BSS, and with it all other RAM a previous program may have left
     data in: everything from the end of .dtext up to the stack pointer.
     The gap before .bss and the space below the stack are unused, and
     nothing below the stack pointer is live.  Only the boot token (before
     .dtext) and the few words of stack in use above it are kept. */
  uint32_t *dest = &_edtext;
  uint32_t *sp;
  asm volatile ("mov %0, sp" : "=r" (sp));
  while (dest < sp) *dest++ = 0;

  /* Copy IVT to RAM */
  uint32_t *src = (uint32_t *) &_vectors;
  dest = &ram_vectors[0];
  while (dest <= &ram_vectors[63])
    *dest++ = *src++;

  /* Switch to IVT now located in RAM */
  SCB->VTOR = (uint32_t) &ram_vectors[0];
}

__attribute__((weak))
void __early_init(void) {
  return;
}

__attribute__ ((noreturn, weak))
void bootloader_main(void) {
  while(1);
}

__attribute__ ((section(".startup"), noreturn))
void Reset_Handler(void) {

  init_crt();
  __early_init();
  bootloader_main();
}
