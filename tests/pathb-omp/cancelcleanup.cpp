// cleanup functions of variables in a parallel construct that is cancelled, and in a loop with exceptions.
#include <cstdio>
#include <omp.h>
#include <atomic>
std::atomic<int> c1, c2, d;
static void e1(int *p) { c1 += *p; }
static void e2(int *p) { c2 += *p; }
struct D { ~D() { d++; } };
int main() { int x __attribute__((cleanup(e1))) = 100;
#pragma omp parallel num_threads(4)
 { int a __attribute__((cleanup(e1))) = 1; D o; int b __attribute__((cleanup(e2))) = 1;
#pragma omp cancel parallel
   c1 += 1000; }
 printf("%d %d %d\n", (int)c1, (int)c2, (int)d);
#pragma omp parallel num_threads(4)
 { int a __attribute__((cleanup(e1))) = 1; int b __attribute__((cleanup(e2))) = 1;
#pragma omp barrier
#pragma omp cancel parallel
   c1 += 1000; }
 printf("%d %d %d\n", (int)c1, (int)c2, (int)d);
#pragma omp parallel for num_threads(4) reduction(+ : x)
 for (int i = 0; i < 8; i++) { D o; int a __attribute__((cleanup(e1))) = 1; if (i % 2) continue; try { D q; int b __attribute__((cleanup(e2))) = 1; if (i % 4 == 0) throw 1; x += i; } catch (int) { x++; } }
 printf("%d %d %d %d\n", (int)c1, (int)c2, (int)d, x); }
