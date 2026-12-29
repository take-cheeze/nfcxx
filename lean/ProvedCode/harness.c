/* Runs the two normalized assembly files under asm/ on a few inputs: a check that normalize.rb's rewrites left
   working code, not a part of any proof. Built and run by test.sh. */
#include <stdint.h>
#include <stdio.h>
int leanf_10_ub(int64_t *ret, int64_t *args); /* ProvedCode.isSmall */
int leanf_3_ub(int64_t *ret, int64_t *args);  /* ProvedCode.clampAdd */
static int bad;
static void small(int64_t a, int64_t want) {
  int64_t r = -1, v[1] = {a};
  if (leanf_10_ub(&r, v) != 1 || r != want) { printf("isSmall %lld: got %lld\n", (long long)a, (long long)r); bad = 1; }
}
static void clamp(int64_t a, int64_t b, int ok, int64_t want) {
  int64_t r = -1, v[2] = {a, b};
  int got = leanf_3_ub(&r, v);
  if (got != ok || r != want) { printf("clampAdd %lld %lld: got %d %lld\n", (long long)a, (long long)b, got, (long long)r); bad = 1; }
}
int main(void) {
  small(0, 1); small(999, 1); small(1000, 0); small(INT64_MAX, 0);
  clamp(0, 0, 1, 0); clamp(400, 599, 1, 999); clamp(400, 600, 1, 1000); clamp(INT64_MAX - 1, 1, 1, 1000);
  clamp(INT64_MAX, 1, 0, -1); /* the sum leaves 63 bits: the entry gives up, the result word untouched */
  puts(bad ? "FAIL" : "ok");
  return bad;
}
