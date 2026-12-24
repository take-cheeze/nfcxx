/* Signed division and remainder by a constant power of two, differences of pointers to elements of several sizes, and
   p - n as an address: shifts and displacements in place of divisions (scripts/qbe-amd64.patch, scripts/pathb-ssa-qbe.rb).
   EXPECT: 0 */
#include <limits.h>
struct s3 { char c[3]; }; struct s16 { long a, b; }; struct s24 { long a, b, c; }; struct s40 { int a[10]; };
#define P2(T, N, K) __attribute__((noinline)) T d##N##K(T x) { return x / ((T)1 << K); } \
                    __attribute__((noinline)) T r##N##K(T x) { return x % ((T)1 << K); }
P2(int, i, 1) P2(int, i, 3) P2(int, i, 29) P2(int, i, 30) P2(long, l, 1) P2(long, l, 4) P2(long, l, 29) P2(long, l, 40)
#define DIFF(T) __attribute__((noinline)) long df_##T(struct T *a, struct T *b) { return a - b; } \
                __attribute__((noinline)) void *mi_##T(struct T *a, long n) { return a - n; }
DIFF(s3) DIFF(s16) DIFF(s24) DIFF(s40)
__attribute__((noinline)) long back(struct s24 *t) { return (t - 1)->b + (t - 2)->c * 10; }
__attribute__((noinline)) int minus(int a) { return 0 - a; }
#define CHECK(T, N, K, x) do { volatile T k_ = (T)1 << K; T v_ = (x); if (d##N##K(v_) != v_ / k_ || r##N##K(v_) != v_ % k_) return __LINE__ % 200 + 1; } while (0)
#define CHECKD(T, n) do { static struct T v_[90]; if (df_##T(v_ + 40, v_ + (n)) != 40 - (n) || df_##T(v_ + (n), v_ + 40) != (n) - 40 \
                          || mi_##T(v_ + 40, 40 - (n)) != v_ + (n)) return __LINE__ % 200 + 1; } while (0)
int main(void) {
  static const int is[] = { 0, 1, -1, 2, -2, 7, -7, 8, -8, 9, -9, INT_MAX, INT_MIN, INT_MIN + 1, 1 << 29, -(1 << 29), -(1 << 29) - 1, 1 << 30 };
  for (unsigned i = 0; i < sizeof is / sizeof *is; i++) {
    long l = is[i], m = l * 0x100000001L;
    CHECK(int, i, 1, is[i]); CHECK(int, i, 3, is[i]); CHECK(int, i, 29, is[i]); CHECK(int, i, 30, is[i]);
    CHECK(long, l, 1, l); CHECK(long, l, 4, l); CHECK(long, l, 29, l); CHECK(long, l, 40, l);
    CHECK(long, l, 1, m); CHECK(long, l, 4, m); CHECK(long, l, 29, m); CHECK(long, l, 40, m);
    if (minus(is[i] == INT_MIN ? 1 : is[i]) != (is[i] == INT_MIN ? -1 : -is[i])) return 210;
  }
  CHECK(long, l, 1, LONG_MIN); CHECK(long, l, 40, LONG_MIN); CHECK(long, l, 40, LONG_MAX);
  for (int n = 0; n < 90; n += 13) { CHECKD(s3, n); CHECKD(s16, n); CHECKD(s24, n); CHECKD(s40, n); }
  { static struct s24 t[3] = { {1, 2, 3}, {4, 5, 6} }; if (back(t + 2) != 35) return 211; }
  return 0;
}
