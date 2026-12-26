/* The clause induction: the value of a variable at the start of each stretch of iterations that a thread runs, from its closed form. */
#include <stdio.h>
#include <string.h>
#include <omp.h>
struct vec { long x, y; };
struct pace { int dx, dy; };
#pragma omp declare induction(walk : (struct vec, struct pace)) \
  inductor(omp_var = ((struct vec){omp_var.x + omp_step.dx, omp_var.y + omp_step.dy})) \
  collector(((struct pace){(int)(omp_step.dx * omp_idx), (int)(omp_step.dy * omp_idx)}))
#pragma omp declare_induction(walk : long, (char *, long)) collector(omp_step * omp_idx) inductor(omp_var += omp_step)
#pragma omp declare induction(turn : unsigned) inductor(omp_var ^= omp_step) collector(omp_idx % 2 ? omp_step : 0)

enum { N = 40 };
static int seen[N];
static long at[N];
static int right(long x0, long by) { int k, ok = 1; for (k = 0; k < N; k++) { ok &= at[k] == x0 && seen[k] == 1; x0 += by; } memset(seen, 0, sizeof seen); return ok; }
#define SEE(k, v) do { int k_ = (k); at[k_] = (v); __sync_fetch_and_add(&seen[k_], 1); } while (0)

int main(void) {
  int i, j, x, two = 2;
  long y;
  double p, sum;
  char text[2 * N + 1], *t;
  struct vec v = {1, 2};
  struct pace s = {3, -1};
  unsigned u;

  x = 5;
#pragma omp parallel for induction(step(3), + : x) num_threads(4)
  for (i = 0; i < N; i++) { SEE(i, x); x += 3; }
  printf("static %d %d\n", x, right(5, 3));

  x = 5; y = 100;
#pragma omp parallel for induction(+, step(two) : x, y) schedule(dynamic, 3) num_threads(4) default(none) shared(at, seen)
  for (int i = N - 1; i >= 0; i--) { SEE(N - 1 - i, x + y); x += 2; y += 2; if (i % 3 == 0) continue; }
  printf("dynamic %d %ld %d\n", x, y, right(105, 4));

  p = 1; sum = 0;
#pragma omp parallel for reduction(+ : sum) induction(step(0.5), * : p) schedule(guided)
  for (i = 0; i < 20; i++) { sum += p; p *= 0.5; }
  printf("power %g %g\n", sum, p);

  y = -7;
#pragma omp parallel num_threads(3)
  {
#pragma omp for collapse(2) induction(relaxed, step(-2), + : y) schedule(static, 1) nowait
    for (i = 0; i < 8; i++)
      for (j = 10; j < 20; j += 2) { SEE(i * 5 + (j - 10) / 2, y); y -= 2; }
#pragma omp barrier
  }
  printf("collapse %ld %d\n", y, right(-7, -2));

  t = text;
#pragma omp parallel for simd induction(strict, step(2), + : t)
  for (i = 0; i < N; i++) { t[0] = 'a' + i % 26; t[1] = '-'; t += 2; }
  *t = 0;
  printf("pointer %.20s %d\n", text, (int)(t - text));

  x = 3;
#pragma omp simd induction(step(1), + : x)
  for (i = 0; i < N; i++) { SEE(i, x); x++; }
  printf("simd %d %d\n", x, right(3, 1));

  x = 4;
#pragma omp parallel
#pragma omp single
#pragma omp taskloop induction(step(5), + : x) grainsize(7)
  for (i = 0; i < N; i++) { SEE(i, x); x += 5; }
  printf("taskloop %d %d\n", x, right(4, 5));

  x = 1;
#pragma omp teams distribute parallel for num_teams(2) thread_limit(2) induction(step(two), + : x)
  for (i = 0; i < N; i++) { SEE(i, x); x += two; }
  printf("teams %d %d\n", x, right(1, 2));

  x = 1;
#pragma omp target teams distribute induction(step(4), + : x) map(tofrom : at, seen)
  for (i = 0; i < N; i++) { SEE(i, x); x += 4; }
  printf("distribute %d %d\n", x, right(1, 4));

#pragma omp parallel for induction(step(s), walk : v) schedule(static, 3)
  for (i = 0; i < N; i++) { SEE(i, v.x * 1000 + v.y); v.x += 3; v.y--; }
  printf("walk %ld %ld %d\n", v.x, v.y, right(1002, 2999));
  t = text; y = 6; u = 9;
#pragma omp parallel for induction(step(2L), walk : t, y) induction(turn, step(5u) : u) schedule(dynamic)
  for (i = 0; i < N; i++) { SEE(i, (t - text) + y * 100 + (u == (i % 2 ? 12u : 9u) ? 0 : 7)); t += 2; y += 2; u ^= 5; }
  printf("walk %d %ld %u %d\n", (int)(t - text), y, u, right(600, 202));

  {
    int a[2][3] = {{1, 2, 3}, {4, 5, 6}};
    int n = two + 1;
    float w[n];
    for (i = 0; i < n; i++) w[i] = i + 1;
#pragma omp parallel for induction(step(2), + : a) induction(step(-1.0f), * : w) schedule(static, 2) num_threads(3)
    for (i = 0; i < N; i++) {
      SEE(i, a[0][0] + a[1][2] * 1000 + (w[2] == (i % 2 ? -3 : 3) ? 0 : 1));
      for (int j = 0; j < 6; j++) a[j / 3][j % 3] += 2;
      for (int j = 0; j < n; j++) w[j] *= -1;
    }
    printf("array %d %d %g %d\n", a[0][0], a[1][2], w[2], right(6001, 2002));
  }
  x = 8;
#pragma omp parallel for induction(step(1), + : x)
  for (i = 0; i < 0; i++) x++;
  printf("none %d\n", x);
}
