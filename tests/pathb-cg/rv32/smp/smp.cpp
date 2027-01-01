// Several harts on qemu's virt machine (-bios none): std::atomic, a local static that all reach at once, and thread_local, with
// the runtime's lock of -march=...a. Prints a line for each check and leaves qemu with the result (tests/pathb-cg/rv32/smp/run.sh).
#include <atomic>
#include <stdint.h>

#define HARTS 4
#define ROUNDS 20000

static void put(const char *s) { while (*s) *(volatile char *)0x10000000 = *s++; }
static std::atomic<int> failed;
static void put_num(uint32_t n) {
  char buf[11];
  int at = 10;
  buf[at] = 0;
  do buf[--at] = (char)('0' + n % 10); while ((n /= 10) != 0);
  put(buf + at);
}
static void check(const char *what, bool ok) {
  put(ok ? "ok: " : "FAIL: ");
  put(what);
  put("\n");
  if (!ok) failed = 1;
}

// The control. Every hart waits halfway through its rounds until all are there (`half`), so all are inside the loop at once:
// that is certain. That updates of a plain counter are then lost is likely but a matter of how the emulator's threads are
// scheduled, so the count is printed and is no check.
static volatile uint32_t plain;
static std::atomic<int> half;
static std::atomic<uint32_t> a32;
static std::atomic<uint64_t> a64;
struct Three { uint32_t a, b, c; };
static std::atomic<Three> a3;

struct Once {
  static std::atomic<int> made;
  int value;
  Once() {
    for (volatile int i = 0; i < 20000; i = i + 1) {} // the others arrive meanwhile
    made.fetch_add(1);
    value = 42;
  }
};
std::atomic<int> Once::made;
__attribute__((noinline)) static int once() {
  static Once o;
  return o.value;
}

static thread_local int mine = 7;
static thread_local int count;

static std::atomic<int> arrived, done, seen_once, own;
static uint32_t box[HARTS];
static std::atomic<uint32_t> full[HARTS];

extern "C" void hart_main(int hart) {
  arrived.fetch_add(1);
  while (arrived.load() < HARTS) {}
  if (once() == 42) seen_once.fetch_add(1);
  for (int i = 0; i < ROUNDS; i++) {
    if (i == ROUNDS / 2) {
      half.fetch_add(1);
      while (half.load() < HARTS) {}
    }
    plain = plain + 1;
    a32.fetch_add(1, std::memory_order_relaxed);
    a64.fetch_add(0x100000001ull);
    Three o = a3.load(), n;
    do n = {o.a + 1, o.b + 2, o.c + 3}; while (!a3.compare_exchange_weak(o, n));
    mine += hart;
    count++;
  }
  // each hart hands a value to the next, which has to see it
  box[hart] = 1000 + hart;
  full[hart].store(1, std::memory_order_release);
  const int from = (hart + HARTS - 1) % HARTS;
  while (!full[from].load(std::memory_order_acquire)) {}
  if (box[from] == 1000u + from && mine == 7 + hart * ROUNDS && count == ROUNDS) own.fetch_add(1);
  done.fetch_add(1);
  if (hart) return;
  while (done.load() < HARTS) {}
  const uint32_t all = HARTS * ROUNDS;
  const Three t = a3.load();
  put("ok: the plain counter lost ");
  put_num(all - plain);
  put(" updates\n");
  check("the harts run at once (all met halfway through the rounds)", half.load() == HARTS);
  check("atomic<uint32_t>", a32.load() == all);
  check("atomic<uint64_t>", a64.load() == all * 0x100000001ull);
  check("atomic of 12 bytes", t.a == all && t.b == 2 * all && t.c == 3 * all);
  check("a local static is made once", Once::made.load() == 1 && seen_once.load() == HARTS);
  check("thread_local, and what a hart published", own.load() == HARTS);
  put(failed.load() ? "TEST FAILED\n" : "TEST PASSED\n");
  *(volatile uint32_t *)0x100000 = failed.load() ? 0x13333 : 0x5555; // qemu's test device: leave
}
