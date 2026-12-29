// What the target's run-time pieces do on the board's CPU (CHECKS=1 of run.sh): std::atomic against a timer interrupt (the
// runtime masks mstatus.MIE), long double, and float arithmetic against the answers of an IEEE host (float_ops.h).
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <irq.h>
#include <generated/csr.h>
#include <generated/soc.h>
#include "float_ops.h"

static volatile uint32_t plain, ticks;
static std::atomic<uint32_t> a32;
static std::atomic<uint64_t> a64;
struct Three { uint32_t a, b, c; };   // (no size of an instruction: the generic calls)
static std::atomic<Three> a3;

static void bump(void) {
  const uint32_t p = plain;
  for (volatile int k = 0; k < 20; k++) {}   // (a window for the interrupt to fall into)
  plain = p + 1;
  a32.fetch_add(1);
  a64.fetch_add(0x100000001ull);
  Three o = a3.load(), n;
  do n = {o.a + 1, o.b + 2, o.c + 3}; while (!a3.compare_exchange_strong(o, n));
}

#ifdef CONFIG_CPU_HAS_INTERRUPT
static void tick(void) {
  timer0_ev_pending_write(1);
  ticks = ticks + 1;
  bump();
}
#endif

__attribute__((noinline)) static long double harmonic(int n) {
  long double s = 0;
  for (int i = 1; i <= n; i++) s += 1.0L / i;
  return s;
}

static int failed;
static void check(const char *what, int ok) {
  printf("%s: %s\n", ok ? "ok" : "FAIL", what);
  failed |= !ok;
}

extern "C" void hellocpp(void) {
  const uint32_t n = 4000;
  printf("ok: start\n");
#ifdef CONFIG_CPU_HAS_INTERRUPT
  irq_attach(TIMER0_INTERRUPT, tick);
  const uint32_t period = 60000;
  timer0_en_write(0);
  timer0_load_write(period);
  timer0_reload_write(period);
  timer0_ev_pending_write(1);
  timer0_ev_enable_write(1);
  irq_setmask(irq_getmask() | (1 << TIMER0_INTERRUPT));
  timer0_en_write(1);
#endif
  for (uint32_t i = 0; i < n; i++) {
    bump();
    if (i % 500 == 499) printf("ok: %lu rounds, %lu interrupts\n", (unsigned long)i + 1, (unsigned long)ticks);
  }
  const uint32_t during = ticks;
  // (the runtime has to leave interrupts on: they still come)
  for (volatile int i = 0; i < 100000; i++) {}
  const uint32_t after = ticks;
#ifdef CONFIG_CPU_HAS_INTERRUPT
  timer0_en_write(0);
  irq_setmask(irq_getmask() & ~(1 << TIMER0_INTERRUPT));

#endif
  const uint32_t all = n + ticks;
  Three t = a3.load();
  printf("ok: %lu interrupts, %lu of them in the loop; the plain counter lost %lu updates\n", (unsigned long)ticks,
         (unsigned long)during, (unsigned long)(all - plain));
#ifdef CONFIG_CPU_HAS_INTERRUPT
  check("the interrupt races the loop (a plain counter loses updates)", plain < all);
#endif
  check("atomic<uint32_t>", a32.load() == all);
  check("atomic<uint64_t>", a64.load() == all * 0x100000001ull);
  check("atomic of 12 bytes", t.a == all && t.b == 2 * all && t.c == 3 * all);
#ifdef CONFIG_CPU_HAS_INTERRUPT
  check("interrupts stay on", during > 50 && after > during);
#endif

  volatile int count = 100;
  volatile long double tiny = 1e-30L;
  long double h = harmonic(count);
  const long long v = (long long)(h * 1e15L);
  check("long double sum of 1/i", v == 5187377517639620ll);
  check("long double keeps 1 + 1e-30", (1.0L + tiny) - 1.0L > 0 && 1.0 + (double)tiny == 1.0);
  volatile double d = 3;
  volatile float q = 2;
  d = 1.0 / d;
  q = q / 3;
  check("volatile double and float", (int)(d * 1e6) == 333333 && (int)(q * 1e6f) > 666665);
  uint32_t got[FLOAT_OPS];
  float_ops(got);
  for (int k = 0; k < FLOAT_OPS; k++) {
    const int ok = got[k] == float_answers[k];
    printf("%s: float %s (%08lx)\n", ok ? "ok" : "FAIL", float_names[k], (unsigned long)got[k]);
    failed |= !ok;
  }
  puts(failed ? "TEST FAILED" : "TEST PASSED");
  printf("END%s\n", RUN);
}
