// the same: which iterations run, with lastprivate and small chunks.
#include <stdio.h>
#include <omp.h>
int main() { int s = 0, a = 0, b = 0, m[5][5] = {};
#pragma omp parallel for collapse(2) reduction(+:s,a) schedule(static, 3) num_threads(3)
 for (int i = 0; i < 5; i++) { int k = i; a += k > 9; for (int j = 0; j < i; j++) { s++; m[i][j] += k + 1; } }
 for (auto &x : m) for (int y : x) b += y;
 int bad = 0; for (int i = 0; i < 5; i++) for (int j = 0; j < 5; j++) bad += m[i][j] != (j < i ? i + 1 : 0);
 printf("%d %d %d %d | ", s, b - 4, bad + 2, a); s = 0; int l = 0;
#pragma omp parallel for collapse(3) reduction(+:s) schedule(dynamic, 2) num_threads(4) lastprivate(l)
 for (int i = 0; i < 4; i++) { int p = i * 10; for (int j = i; j < 4; j++) { int q = p + j; for (int k = 0; k <= j - i; k++) { if (q != i * 10 + j) s += 1000; s++; l = i * 100 + j * 10 + k; } p += 0; } }
 printf("%d %d\n", s, l == 330); }
