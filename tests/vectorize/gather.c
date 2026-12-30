// Reads at computed places (gathers): tables, chains of them, signed places, sums, and what must stay as it is: a store into the
// table that is read, a pointer that the stores may write, a read under a condition. The answers are those of gcc's scalar loops.
#include <stdint.h>
#include <stdio.h>
static int tab[65536];
static float ftab[4096];
static int small_tab[64];
#define NI __attribute__((noinline))
NI void lag(uint8_t *restrict d, const uint8_t *a, const uint8_t *b, int n) { for (int x = 0; x < n; x++) d[x] = (uint8_t)tab[(uint16_t)(a[x] * 256 + b[x])]; }
NI void flt(float *d, const uint8_t *a, int n) { for (int x = 0; x < n; x++) d[x] = ftab[a[x] * 16 + 3] * 0.5f; }
NI void chain(int *d, const uint8_t *a, int n) { for (int x = 0; x < n; x++) d[x] = tab[tab[a[x]] & 1023] + 1; }
NI void sgn(int *d, const int8_t *a, int n) { for (int x = 0; x < n; x++) d[x] = (tab + 1000)[a[x]]; }
NI void isgn(int *d, const int *a, int n) { for (int x = 0; x < n; x++) d[x] = (tab + 1000)[a[x]]; }
NI void uns(int *d, const uint32_t *a, int n) { for (int x = 0; x < n; x++) d[x] = tab[a[x]]; }
NI long sum(const int *t, const uint8_t *a, int n) { int s = 0; for (int x = 0; x < n; x++) s += t[a[x]]; return s; }
NI void ptr(int *d, const int *t, const uint8_t *a, int n) { for (int x = 0; x < n; x++) d[x] = t[a[x]]; }
NI void into(int *d, const uint8_t *a, int n) { for (int x = 0; x < n; x++) d[x] = small_tab[a[x] & 63] + 1; }
NI void cond(int *d, const uint8_t *a, int n) { for (int x = 0; x < n; x++) d[x] = a[x] < 64 ? small_tab[a[x]] : -1; }
static unsigned long long h(const void *p, size_t n) { const unsigned char *c = p; unsigned long long r = 1; while (n--) r = r * 131 + *c++; return r; }
int main(void) {
  static uint8_t a[5000], b[5000], du[5000]; static int d[5000], ia[5000]; static uint32_t ua[5000]; static float fd[5000];
  for (int i = 0; i < 65536; i++) tab[i] = i * 7 + 3;
  for (int i = 0; i < 4096; i++) ftab[i] = i * 0.25f;
  for (int i = 0; i < 64; i++) small_tab[i] = i * 5;
  for (int i = 0; i < 5000; i++) a[i] = i * 37 + 11, b[i] = i * 91 + i / 7, ia[i] = (i * 13) % 900 - 450, ua[i] = (i * 29) % 60000;
  unsigned long long r = 0;
  for (int n = 0; n <= 70; n++) {
    lag(du, a + n % 3, b, n); r = r * 31 + h(du, n + 8);
    flt(fd, a, n); r = r * 31 + h(fd, n * 4 + 16);
    chain(d, a, n); r = r * 31 + h(d, n * 4 + 16);
    sgn(d, (const int8_t *)a, n); r = r * 31 + h(d, n * 4 + 16);
    isgn(d, ia, n); r = r * 31 + h(d, n * 4 + 16);
    uns(d, ua, n); r = r * 31 + h(d, n * 4 + 16);
    r = r * 31 + sum(tab, a, n);
    ptr(d, tab, a, n); r = r * 31 + h(d, n * 4 + 16);
    cond(d, a, n); r = r * 31 + h(d, n * 4 + 16);
  }
  lag(du, a, b, 5000); r = r * 31 + h(du, 5000);
  chain(d, a, 4999); r = r * 31 + h(d, 4999 * 4);
  /* stores into the table that is read: the scalar loop's order */
  for (int off = -9; off <= 9; off++) {
    for (int i = 0; i < 64; i++) small_tab[i] = i * 5;
    into(small_tab + 20 + off, b, 40); r = r * 31 + h(small_tab, sizeof small_tab);
  }
  /* a pointer: whatever it points to */
  for (int off = -9; off <= 9; off++) {
    for (int i = 0; i < 100; i++) d[i] = i * 3;
    { static uint8_t k[64]; for (int i = 0; i < 64; i++) k[i] = (i * 7) % 60; ptr(d + 20 + off, d, k, 40); r = r * 31 + h(d, 400); }
  }
  printf("%llx\n", r);
  return 0;
}
