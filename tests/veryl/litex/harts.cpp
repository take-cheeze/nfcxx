// The board's two harts (HARTS=2 CHECKS=1 of run.sh, soc.py): std::atomic and a local static that both reach at once, with
// the SoC's lock in place of the runtime's (the minimal VexRiscv has no atomic instructions). tests/pathb-cg/rv32/smp has
// harts with the A extension, on qemu, and thread_local there.
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <generated/csr.h>

extern "C" unsigned __nfcxx_atomic_lock(void) {
  unsigned s;
  __asm__ volatile("csrrci %0, mstatus, 8" : "=r"(s) : : "memory");
  while (harts_lock_read()) {}
  return s & 8;
}
extern "C" void __nfcxx_atomic_unlock(unsigned s) {
  harts_lock_write(0);
  __asm__ volatile("csrs mstatus, %0" : : "r"(s) : "memory");
}
// the guards of local statics, which the runtime has only for harts with the A extension
#define NFCXX_RV32_GUARDS
extern "C" {
#include "../../../be/nfcxx_guard32.c"
}

#define ROUNDS 3000

static volatile uint32_t plain; // the control: two harts at once lose updates of it
static std::atomic<uint32_t> a32;
static std::atomic<uint64_t> a64;
struct Three { uint32_t a, b, c; };
static std::atomic<Three> a3;

struct Once {
  static std::atomic<int> made;
  int value;
  Once() noexcept {
    for (volatile int i = 0; i < 2000; i = i + 1) {} // the other hart arrives meanwhile
    made.fetch_add(1);
    value = 42;
  }
};
std::atomic<int> Once::made;
__attribute__((noinline)) static int once() {
  static Once o;
  return o.value;
}

static std::atomic<int> arrived, done, seen_once;
static uint32_t box[2];
static std::atomic<uint32_t> full[2];
static std::atomic<int> handed;

static void work(int hart) {
  arrived.fetch_add(1);
  while (arrived.load() < 2) {}
  if (once() == 42) seen_once.fetch_add(1);
  // the control first, with no lock in between, which would put the harts into step
  for (int i = 0; i < ROUNDS; i++) {
    const uint32_t p = plain;
    for (volatile int k = 0; k < 4; k = k + 1) {} // (a window for the other hart)
    plain = p + 1;
  }
  for (int i = 0; i < ROUNDS; i++) {
    a32.fetch_add(1);
    a64.fetch_add(0x100000001ull);
    Three o = a3.load(), n;
    do n = {o.a + 1, o.b + 2, o.c + 3}; while (!a3.compare_exchange_weak(o, n));
  }
  // each hart hands a value to the other, which has to see it
  box[hart] = 1000 + hart;
  full[hart].store(1, std::memory_order_release);
  while (!full[1 - hart].load(std::memory_order_acquire)) {}
  if (box[1 - hart] == 1000u + (1 - hart)) handed.fetch_add(1);
  done.fetch_add(1);
}

extern "C" { __attribute__((used)) uint32_t hart1_stack[512]; }
extern "C" __attribute__((used, noreturn)) void hart1_main(void) {
  work(1);
  for (;;) {}
}
extern "C" void hart1_start(void); // (the entry: no C function, which would use the stack before it has one)
__asm__(".pushsection .text\n.globl hart1_start\nhart1_start:\n la sp, hart1_stack + 2048\n j hart1_main\n.popsection");
// The static's constructor cannot throw, but the code that would undo a throwing one is there all the same, and LiteX links no
// unwinder.
extern "C" void _Unwind_Resume(void *) { for (;;) {} }
extern "C" void __gxx_personality_v0() {}

static int failed;
static void check(const char *what, int ok) {
  printf("%s: %s\n", ok ? "ok" : "FAIL", what);
  failed |= !ok;
}

extern "C" void hellocpp(void) {
  printf("ok: start\n");
  // where the second hart comes out of reset (soc.py): a jump to hart1_start
  volatile uint32_t *reset = (volatile uint32_t *)0x407ff000;
  const uint32_t to = (uint32_t)(uintptr_t)&hart1_start;
  reset[0] = 0x2b7u | ((to + 0x800u) & 0xfffff000u);   // lui t0, %hi
  reset[1] = 0x28067u | ((to & 0xfffu) << 20);         // jalr zero, %lo(t0)
  harts_lock_write(0);
  harts_run_write(1);
  work(0);
  while (done.load() < 2) {}
  const uint32_t all = 2 * ROUNDS;
  const Three t = a3.load();
  printf("ok: the plain counter lost %lu of %lu updates\n", (unsigned long)(all - plain), (unsigned long)all);
  check("the harts race (a plain counter loses updates)", plain < all);
  check("atomic<uint32_t>", a32.load() == all);
  check("atomic<uint64_t>", a64.load() == all * 0x100000001ull);
  check("atomic of 12 bytes", t.a == all && t.b == 2 * all && t.c == 3 * all);
  check("a local static is made once", Once::made.load() == 1 && seen_once.load() == 2);
  check("what each hart published", handed.load() == 2);
  puts(failed ? "TEST FAILED" : "TEST PASSED");
  printf("END%s\n", RUN);
}
