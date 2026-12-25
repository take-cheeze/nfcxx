// EXPECT: 0
/* Volatile loads are QBE's vload operations (scripts/qbe-amd64.patch): every one is made, in order, and none is merged with
   another load or moved. A timer signal changes the objects while the loops wait. */
#include <signal.h>
#include <sys/time.h>
static volatile sig_atomic_t tick; static volatile unsigned char uc = 200; static volatile signed char sc = -3;
static volatile unsigned short us = 65000; static volatile short ss = -300; static volatile unsigned u = 4000000000u;
static volatile long l = -1L << 40; static volatile float f = 1.5f; static volatile double d = -2.25;
static int plain;
static void on(int s) { signal(s, on); plain++; tick++; }
struct S { int pad[9]; volatile int v; } g[4];
static int field(struct S *p, int i) { return p[i].v + p[i].v; }
static int unused(volatile int *p) { *p; (void)*p; return *p * 0; }
static int inloop(volatile int *p, int n) { int s = 0; for (int i = 0; i < n; i++) s += *p & 0xff; return s; }
int main(void) {
  struct itimerval t = {{0, 1000}, {0, 1000}};
  if (uc != 200 || sc != -3 || us != 65000 || ss != -300 || u != 4000000000u || l != -1L << 40 || f != 1.5f || d != -2.25) return 1;
  uc++; sc--; if (uc != 201 || sc != -4) return 2;
  g[2].v = 21; if (field(g, 2) != 42) return 3;
  { volatile int x = 5; int a = x; x = 6; if (a + x != 11 || unused(&x)) return 4; x = 0x1ff; if (inloop(&x, 10) != 2550) return 5; }
  signal(SIGALRM, on); setitimer(ITIMER_REAL, &t, 0);
  while (tick < 3) ;                 /* a load kept out of the loop would wait for ever */
  { int seen = tick; while (tick == seen) ; }
  return plain >= 4 ? 0 : 6;
}
