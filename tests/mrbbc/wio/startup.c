/* The start of the Wio test ELF (tests/mrbbc/wio/build.sh --elf; wio.ld): the Cortex-M vector table and a reset handler
 * that copies .data, zeroes .bss, turns the FPU on (the code is built for -mfloat-abi=hard), opens newlib's semihosting
 * streams (librdimon: stdout, stderr and exit reach the host through qemu-system-arm -semihosting) and runs main, the
 * runtime's driver (tests/mrbbc/runtime/driver.c). A fault prints its name and exits with status 3 instead of hanging.
 * The heap's break is this file's (the ELF is linked with -Wl,--wrap=_sbrk): librdimon's _sbrk refuses to grow the heap past
 * the stack pointer, which is inside the heap while a fiber runs (a fiber's stack is malloc'd), so a fiber could not allocate;
 * here the limit is wio.ld's mrbbc_wio_heap_limit, the bottom of the main stack.
 * On a real Wio Terminal the Arduino core is the start-up code instead (docs/notes/mrbbc-pathb.md, "Wio Terminal"). C99. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

extern uint32_t _sidata[], _sdata[], _edata[], _sbss[], _ebss[], _estack[];
extern char end[], mrbbc_wio_heap_limit[];
extern int main(int argc, char **argv);
extern void initialise_monitor_handles(void);
extern void __libc_init_array(void);

/* newlib's __libc_init_array calls these (crti.o has them; the ELF is linked with -nostartfiles) */
void _init(void) {}
void _fini(void) {}

void *__wrap__sbrk(ptrdiff_t incr);
void *__wrap__sbrk(ptrdiff_t incr) {
  static char *brk = NULL;
  char *prev;
  if (brk == NULL) brk = end;
  if (incr > mrbbc_wio_heap_limit - brk || incr < end - brk) {
    errno = ENOMEM;
    return (void *)-1;
  }
  prev = brk;
  brk += incr;
  return prev;
}

void mrbbc_wio_reset(void) {
  static char name[] = "wio";
  static char *argv[] = {name, NULL};
  memcpy(_sdata, _sidata, (size_t)((char *)_edata - (char *)_sdata));
  memset(_sbss, 0, (size_t)((char *)_ebss - (char *)_sbss));
  *(volatile uint32_t *)0xE000ED88u |= 0xFu << 20; /* CPACR: CP10 and CP11, full access */
  __asm__ volatile("dsb\n\tisb" ::: "memory");
  initialise_monitor_handles();
  __libc_init_array();
  exit(main(1, argv));
}

static void fault(const char *what) {
  (void)write(2, what, strlen(what));
  _exit(3);
}
static void nmi(void) { fault("NMI\n"); }
static void hard_fault(void) { fault("HardFault\n"); }
static void mem_fault(void) { fault("MemManage fault\n"); }
static void bus_fault(void) { fault("BusFault\n"); }
static void usage_fault(void) { fault("UsageFault\n"); }
static void other(void) { fault("unexpected exception\n"); }

typedef void (*mrbbc_wio_vector)(void);
__attribute__((section(".isr_vector"), used)) const mrbbc_wio_vector mrbbc_wio_vectors[16] = {
    (mrbbc_wio_vector)(uintptr_t)_estack, mrbbc_wio_reset, nmi, hard_fault, mem_fault, bus_fault, usage_fault,
    other, other, other, other, other, other, other, other, other};
