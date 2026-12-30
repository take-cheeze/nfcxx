// Extensions of w values in vector loops (fits.sh): the masks and shifts go away where the value's range says that they are
// identities, and stay where it does not. The answers are those of gcc's scalar loops.
#include <stdint.h>
#include <stdio.h>
#define NI __attribute__((noinline))
static inline uint8_t lo8(uint8_t a, uint8_t b) { return a < b ? a : b; }
static inline uint8_t hi8(uint8_t a, uint8_t b) { return a > b ? a : b; }
static inline int8_t shi8(int8_t a, int8_t b) { return a > b ? a : b; }
static inline int16_t hi16(int16_t a, int16_t b) { return a > b ? a : b; }
/* (a float in each, so that the lanes are of 4 bytes) */
NI void pick(float *d, const uint8_t *a, const uint8_t *b, const uint8_t *c, int n) {   // fits: minima and maxima of bytes
  for (int x = 0; x < n; x++) d[x] = (float)(int)(uint8_t)(hi8(hi8(a[x], b[x]), c[x]) - lo8(lo8(a[x], b[x]), c[x])) * 0.5f;
}
NI void wraps(float *d, const uint8_t *a, const uint8_t *b, int n) {   // does not fit: sums and differences
  for (int x = 0; x < n; x++) d[x] = (float)(int)(uint8_t)(a[x] + b[x]) + (float)(int)(int8_t)(a[x] - b[x]) * 0.25f + (float)(int)(uint8_t)(a[x] - b[x]) * 1000.f;
}
NI void sign(float *d, const int8_t *a, const int8_t *b, int n) {   // fits signed; not unsigned
  for (int x = 0; x < n; x++) d[x] = (float)(int)(int8_t)shi8(a[x], b[x]) + (float)(int)(uint8_t)shi8(a[x], b[x]) * 1000.f;
}
NI void twice(float *d, const uint8_t *a, const uint8_t *b, int n) {   // a cast of a cast, then a maximum of 16-bit values
  for (int x = 0; x < n; x++) {
    int16_t s = (int16_t)(int16_t)(a[x] * 300 - b[x] * 77), t = (int16_t)(b[x] * 250);
    d[x] = (float)(int)(int16_t)(int16_t)hi16(s, t) + (float)(int)(uint16_t)hi16(s, t) * 100.f;
  }
}
NI void bytes(uint8_t *d, const uint8_t *a, const uint8_t *b, int n) {
  for (int x = 0; x < n; x++) d[x] = (uint8_t)hi8(a[x], (uint8_t)(a[x] + b[x]));
}
static inline uint8_t chosen(int c, uint8_t a, uint8_t b) { return (uint8_t)(b ^ ((a ^ b) & -(uint8_t)c)); }
NI void choose(float *d, const int *k, const uint8_t *a, const uint8_t *b, int n) {   // -(a comparison) is its mask
  for (int x = 0; x < n; x++) d[x] = (float)(int)chosen(k[x] > 26, a[x], chosen(k[x] > -1, b[x], 7)) + (float)-(k[x] == 3) * 1000.f;
}
static unsigned long long h(const void *p, size_t n) { const unsigned char *c = p; unsigned long long r = 1; while (n--) r = r * 131 + *c++; return r; }
int main(void) {
  static uint8_t a[600], b[600], c[600], du[600]; static float d[600]; static int k[600];
  for (int i = 0; i < 600; i++) k[i] = i * 7 % 61 - 20;
  for (int i = 0; i < 600; i++) a[i] = i * 37 + 11, b[i] = i * 91 + i / 7, c[i] = i * 201 + 5;
  unsigned long long r = 0;
  for (int n = 0; n <= 70; n++) {
    pick(d, a + n % 3, b, c, n); r = r * 31 + h(d, n * 4 + 16);
    wraps(d, a, b, n); r = r * 31 + h(d, n * 4 + 16);
    sign(d, (const int8_t *)a, (const int8_t *)b, n); r = r * 31 + h(d, n * 4 + 16);
    twice(d, a, b, n); r = r * 31 + h(d, n * 4 + 16);
    choose(d, k, a, b, n); r = r * 31 + h(d, n * 4 + 16);
    bytes(du, a, b, n); r = r * 31 + h(du, n + 16);
  }
  pick(d, a, b, c, 600); r = r * 31 + h(d, sizeof d);
  twice(d, a, b, 600); r = r * 31 + h(d, sizeof d);
  printf("%llx\n", r);
  return 0;
}
