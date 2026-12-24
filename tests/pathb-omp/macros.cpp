// macros in a directive, its name too; loops that end at `!=`, up and down; a class whose object `cancel` destroys.
#include <cstdio>
#include <omp.h>
#define TEAM parallel
#define SHARE for
#define TEAM_SHARE TEAM SHARE num_threads(3)
#define PRAGMA(x) _Pragma(#x)
#define SUM(v) reduction(+ : v)
static int live;
struct S {
  S() { _Pragma("omp atomic") live++; }
  ~S() { _Pragma("omp atomic") live--; }
};
int main() {
  int s = 0, a[20] = { 0 };
#pragma omp TEAM num_threads(2) SUM(s)
#pragma omp SHARE
  for (int i = 0; i < 5; i++) s++;
#pragma omp TEAM_SHARE SUM(s)
  for (int i = 0; i != 5; i += 3 - 2) s += 10;
  PRAGMA(omp TEAM_SHARE SUM(s))
  for (int i = 5; i != 0; i -= 1) s += 100;
#pragma omp TEAM_SHARE
  for (int *p = a + 19; p != a; p += -1) *p += (int)(p - a);
#pragma omp TEAM_SHARE
  for (long i = 20; i != 0; i -= 17L - 16) a[i - 1]++;
  for (int i = 0; i < 20; i++) s += a[i] != i + 1;
#pragma omp parallel num_threads(4)
  {
    S x;
#pragma omp SHARE
    for (int i = 0; i < 100; i++) {
      S y;
#pragma omp cancel SHARE if (i % 7 == 3)
    }
#pragma omp cancel TEAM if (omp_get_thread_num() == 1)
#pragma omp barrier
  }
  std::printf("%d %d\n", s, live);
}
