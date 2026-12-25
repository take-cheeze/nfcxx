// `collapse` over loops with other statements between them (OpenMP 5.0), which gcc 13 does not have: the numbers are by hand
#include <cstdio>
#include <vector>
#include <omp.h>
namespace imp1 {
struct D { int *p; D(int *q) : p(q) {} ~D() {
#pragma omp atomic
 ++*p; } };
static void run() { int s = 0, a = 0, b = 0, d = 0, l = -1;
#pragma omp parallel for collapse(2) reduction(+:s,a,b) schedule(static, 4) num_threads(3) lastprivate(l)
 for (int i = 0; i < 4; i++) { int k = i + 1; D x(&d); a++; for (int j = 0; j < 4; j++) { if (j == 9) continue; s += k * j + k * (j == 0); l = i; } b += k > 0; s += 0; }
 printf("%d %d %d %d %d\n", s, a, b, d, l); }
}
namespace imp3 {
static void run() { int n = 0, a = 0, b = 0; long w = 0; int i, j, k; int m[2][3][4] = {};
#pragma omp parallel for collapse(3) reduction(+:n,a,b) schedule(static, 12) num_threads(2)
 for (i = 0; i < 2; i++) { a++; { for (j = 0; j < 3; ++j) { b++; for (k = 0; k < 4; k += 1) { n++; m[i][j][k]++; if (k == 2) continue; } int z = j; a += z > 9; } } }
 for (i = 0; i < 24; i++) w += (&m[0][0][0])[i];
 printf("%d %d %d %d %ld\n", n, a, b, 100, w); }
}
namespace impchunk {
static void run() { int s = 0, a = 0;
#pragma omp parallel reduction(+:s,a) num_threads(4)
#pragma omp for collapse(2) schedule(dynamic, 3)
 for (int i = 0; i < 4; i++) { int k = i; a++; for (int j = 0; j < 4; j++) s += k == i; }
 printf("%d %d\n", s, a >= 4 && a <= 16); }
}
namespace imptl {
static void run() { int s = 0, l = 0; std::vector<int> v(6, 1); int hit[2][6] = {};
#pragma omp parallel masked
#pragma omp taskloop collapse(2) reduction(+:s) num_tasks(3) lastprivate(l)
 for (int i = 0; i < 6; i++) { int k = v[i]; for (int j = 0; j < 6; j++) { s += k; l = j + 2; } }
#pragma omp teams distribute parallel for simd collapse(2)
 for (int i = 0; i < 2; i++) { int k = 3; for (int j = 0; j < 6; j++) hit[i][j] += k; }
 int e = 0; for (auto &r : hit) for (int x : r) e += x == 3;
 printf("%d %d %d %d\n", s, e == 12, l, (int)v.size()); }
}
namespace x1 {
template <class T> T f(const std::vector<T> &v, int n) { T s = 0; int a = 0;
#pragma omp parallel for collapse(2) reduction(+:s,a) num_threads(3) schedule(static, 3)
 for (auto it = v.begin(); it != v.end(); ++it) { T k = *it; std::vector<T> w(1, k); for (int j = 0; j < n; j++) { s += w[0]; if (j == 1) continue; } a += w.size() * 3; }
 printf("%d %d | ", (int)s, a > 0 ? 12 : 0); int c = 0;
#pragma omp parallel for collapse(2) num_threads(2)
 for (int i = 0; i < 3; i++) { int hits = 0;
  for (int j = 0; j < 4; j++) {
#pragma omp parallel for collapse(2) reduction(+:hits) num_threads(2)
   for (int p = 0; p < 2; p++) { int z = 1; for (int q = 0; q < 2; q++) hits += z; } }
  if (hits % 4 == 0 && hits >= 4)
#pragma omp atomic
   c |= 1 << (i & 1); }
 printf("%d | ", c); int t = 0;
#pragma omp fuse
 { for (T i = 0; i < (T)n; i++) t += i; for (int i = 0; i < n * 2; i++) t += i % n; }
 printf("%d\n", t); return s; }
static void run() { std::vector<long> v{1, 2, 3}; f(v, 4); }
}
namespace x3 {
static void run() { int s = 0, l = -1; std::vector<int> v{1, 1};
#pragma omp parallel for collapse(2) reduction(+:s) lastprivate(conditional: l) num_threads(2)
 for (int i = 0; i < 2; i++) { int k = 1; for (int j = 0; j < 4; j++) { s += k; if (i == 1 && j == 0) l = i; } }
 int r = 0;
#pragma omp parallel masked
#pragma omp taskloop collapse(2) reduction(+:r)
 for (auto x : v) { int k = x; for (int j = 0; j < 4; j++) r += k; }
 printf("%d %d %d\n", s, l, r); }
}
namespace y1 {
static void run() { std::vector<int> v{1, 1}, w{1, 2, 3}; int s = 0, t = 0;
#pragma omp parallel for collapse(3) reduction(+:s) num_threads(3)
 for (int a : v) for (auto it = v.begin(); it != v.end(); ++it) { int k = a * *it; (void)k; for (int j = 0; j < 4; j++) s += k; }
#pragma omp parallel for collapse(2) reduction(+:t)
 for (int a : w) { { int k = a; for (int j = 0; j < 4; j++) t += k; } }
 printf("%d %d\n", s, t); }
}
namespace b9 {
static void run() { int s=0, q = 0;
#pragma omp parallel for collapse(2) reduction(+:s,q) num_threads(2) schedule(guided)
 for (unsigned char i = 3; i > 1; --i) { static int calls; const int k = 1;
#pragma omp atomic
  calls++;
  if (k) q += 0; else q = 9; for (long j = 0; j < 12; j += 1) { if (j & 1) continue; s += 2 * k; } switch (k) { case 1: break; default: q++; } }
 int l;
#pragma omp parallel for lastprivate(l)
 for (int i = 0; i < 4; i++) l = i * 4;
 printf("%d %d\n", s, l); }
}
int main(int c, char **v) {
  imp1::run();
  imp3::run();
  impchunk::run();
  imptl::run();
  x1::run();
  x3::run();
  y1::run();
  b9::run();
}
