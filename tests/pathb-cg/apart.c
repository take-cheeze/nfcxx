// Arrays that the vectorizer (tools/pathb-cg/vec.cpp) takes as apart without a test, and pointers that look alike but point
// into a local array, so that the test has to stay. Prints sums that are those of the loops one element at a time.
#include <stdio.h>
#include <string.h>
static int g1[300], g2[300];
int *volatile held;
__attribute__((noinline)) int apart(void) {
  int a[256], b[256];
  for (int x = 0; x < 256; x++) a[x] = g1[x] + 1, b[x] = g2[x] * 3;
  int s = 0;
  for (int x = 0; x < 256; x++) s = s * 31 + a[x] + b[x];
  return s;
}
__attribute__((noinline)) int loaded(void) {
  int a[257];
  memcpy(a, g1, sizeof a);
  held = a;
  int *q = held;
  for (int x = 0; x < 256; x++) a[x + 1] = q[x] + 1;
  int s = 0;
  for (int x = 0; x < 257; x++) s = s * 31 + a[x];
  return s;
}
__attribute__((noinline)) int offset(long off) {
  int a[257];
  memcpy(a, g1, sizeof a);
  held = a;
  const char *q = (const char *)held;
  const int *r = (const int *)(q + off);
  for (int x = 0; x < 256; x++) a[x + 1] = r[x] + 1;
  int s = 0;
  for (int x = 0; x < 257; x++) s = s * 31 + a[x];
  return s;
}
int main(void) {
  for (int x = 0; x < 300; x++) g1[x] = x * 7 + 1, g2[x] = 1000 - x;
  printf("%d %d %d\n", apart(), loaded(), offset(0));
  return 0;
}
