// With -fno-exceptions too (run.sh): the cleanup functions in a cancelled construct that has objects.
#include <cstdio>
#include <atomic>
std::atomic<int> c, d;
static void e(int *p) { c += *p; }
struct D { ~D() { d++; } };
int main() {
#pragma omp parallel num_threads(4)
  { int a __attribute__((cleanup(e))) = 1; D o; int b __attribute__((cleanup(e))) = 10;
#pragma omp cancel parallel
    c += 1000; }
  printf("%d %d\n", (int)c, (int)d); }
