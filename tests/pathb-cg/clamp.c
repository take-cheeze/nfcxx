// A choice and then a choice from its value (min, then max) whose result is not used, as in a helper that the image filters'
// generator writes (host_image.rb). Jump threading took the way on which the first one's value is known past the second
// test, which left branches that the vectorizer does not take (opt.cpp leaves such a pair to ifconvert). Clamps that are
// used, bounds in the wrong order, and a second choice with a side that does more than choose must still be C's.
#include <stdio.h>
static int lower(int a, int b) { return a < b ? a : b; }
static int higher(int a, int b) { return a > b ? a : b; }
__attribute__((noinline)) void unused(int *restrict o, const unsigned char *restrict v, int add, int n) {
  for (int k = 0; k < n; k++) {
    int t = higher(lower(add - v[k], 100), 7);
    o[k] = higher(lower(v[k] + add, 90), 0) * 1920;
  }
}
int calls;
__attribute__((noinline)) void count(int by) { calls += by; }
// lo > hi: min then max is lo, whatever x
__attribute__((noinline)) int crossed(int x) { int t = higher(lower(x, 3), 10); return higher(lower(x, 3), 10); }
// the second choice is followed by a call on one way: it stays a branch, and is taken just when C says
__attribute__((noinline)) int called(int x) {
  int y = x < 100 ? x : 100;
  if (y > 7) return 0 + y;
  count(1000 + y);
  return 7;
}
int main(void) {
  static unsigned char v[1000];
  static int o[1000];
  for (int k = 0; k < 1000; k++) v[k] = k * 37 + k / 256;
  long long s = 0;
  for (int add = -200; add <= 200; add += 50) {
    unused(o, v, add, 997);
    for (int k = 0; k < 997; k++) {
      volatile int a = v[k] + add; // (read one at a time: the same in scalar code)
      int x = a < 90 ? a : 90;
      x = x > 0 ? x : 0;
      s += o[k] != x * 1920;
    }
  }
  for (int x = -20; x < 120; x++) s += crossed(x) != 10, s += called(x) != (x > 100 ? 100 : x > 7 ? x : 7);
  int want = 0;
  for (int x = -20; x <= 7; x++) want += 1000 + x;
  printf("%s\n", !s && calls == want ? "ok" : "wrong");
  return 0;
}
