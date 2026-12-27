// Indexes and shift counts whose checks boundschecks (tools/pathb-cg/opt.cpp) takes away, and ones whose checks have to stay: run as
// "bounds NAME [a [b]]"; an access out of its array, or a shift by 32 or more, ends the program (tests/pathb-cg/run.sh).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const unsigned char t10[10] = {1,2,3,4,5,6,7,8,9,10};
__attribute__((noinline)) int upto(int n) { int s = 0; for (int x = 0; x < n; x++) s += t10[x]; return s; }
__attribute__((noinline)) int le10(void) { int s = 0; for (int x = 0; x <= 10; x++) s += t10[x]; return s; }
__attribute__((noinline)) int lt10(void) { int s = 0; for (int x = 0; x < 10; x++) s += t10[x]; return s; }
__attribute__((noinline)) int from(int a) { int s = 0; for (int x = a; x < 10; x++) s += t10[x]; return s; }
__attribute__((noinline)) int down(int n) { int s = 0; for (int x = 9; x > n; x--) s += t10[x]; return s; }
__attribute__((noinline)) int uns(unsigned n) { int s = 0; for (unsigned x = 0; x < n; x++) s += t10[x]; return s; }
__attribute__((noinline)) int mask(int i) { return t10[i & 15]; }
__attribute__((noinline)) int mask7(int i) { return t10[i & 7]; }
__attribute__((noinline)) int scaled(int i) { return t10[(i & 3) * 4]; }
__attribute__((noinline)) int mins(int n, int at) { int s = 0; int m = n - at < 12 ? n - at : 12; for (int x = 0; x < m; x++) s += t10[x]; return s; }
__attribute__((noinline)) int mins9(int n) { int s = 0; int m = n < 9 ? n : 9; for (int x = 0; x < m; x++) s += t10[x]; return s; }
__attribute__((noinline)) int maxs(int n) { int s = 0; int m = n > 9 ? n : 9; for (int x = 0; x < m; x++) s += t10[x]; return s; }
__attribute__((noinline)) int step3(int n) { int s = 0; for (int x = 0; x < n; x += 3) s += t10[x]; return s; }
__attribute__((noinline)) int shifts(int v, int i) { return v >> ((i & 7) * 8); }
__attribute__((noinline)) int shift3(int v, int i) { return v >> ((i & 3) * 8); }
__attribute__((noinline)) int two(int n) { int s = 0; for (int x = 0; x < 100; x++) { if (x < n) s += t10[x]; } return s; }
int main(int argc, char **argv) {
  const char *w = argv[1]; int a = argc > 2 ? atoi(argv[2]) : 0, b = argc > 3 ? atoi(argv[3]) : 0;
#define IS(f) !strcmp(w, #f)
  int r = IS(upto) ? upto(a) : IS(le10) ? le10() : IS(lt10) ? lt10() : IS(from) ? from(a) : IS(down) ? down(a) : IS(uns) ? uns(a) : IS(mask) ? mask(a) : IS(mask7) ? mask7(a) : IS(scaled) ? scaled(a)
    : IS(mins) ? mins(a, b) : IS(mins9) ? mins9(a) : IS(maxs) ? maxs(a) : IS(step3) ? step3(a) : IS(shifts) ? shifts(a, b) : IS(shift3) ? shift3(a, b) : IS(two) ? two(a) : -1;
  printf("%d\n", r); return 0; }
