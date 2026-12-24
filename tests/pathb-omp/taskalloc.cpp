// allocate on tasks and taskloops: the private copies are in the memory of the allocator, or have the alignment.
#include <cstdint>
#include <cstdio>
#include <string>
#include <omp.h>
static int live;
struct S {
  int v; S(int n) : v(n) { live++; } S(const S &o) : v(o.v) { live++; } ~S() { live--; }
};
static bool at(const void *p, unsigned n) { return (reinterpret_cast<std::uintptr_t>(p) & (n - 1)) == 0; }
int main() {
  omp_alloctrait_t tr[1] = {{omp_atk_alignment, 256}};
  omp_allocator_handle_t al = omp_init_allocator(omp_default_mem_space, 1, tr);
  int x = 3, y = 0, r = 0, bad = 0, sum = 0;
  std::string s = "a string that is long enough for the heap";
  {
    S c(7);
#pragma omp task firstprivate(x, s, c) private(y) shared(r, bad) allocate(al : x, y, s) allocate(allocator(al), align(512) : c)
    {
      y = 1; s += "!"; c.v++;
      if (!at(&x, 256) || !at(&y, 256) || !at(&s, 256) || !at(&c, 512)) bad++;
      r = x + y + (int)s.size() + c.v; x = 0;
    }
#pragma omp taskwait
    std::printf("%d %d %d %d %d\n", r, bad, x, c.v, live);
  }
  char k = 5;
#pragma omp task firstprivate(k) shared(r, bad) allocate(align(128) : k)
  { if (!at(&k, 128)) bad++; r = k; }
#pragma omp taskwait
#pragma omp parallel num_threads(3)
#pragma omp single
#pragma omp taskloop firstprivate(x) allocate(al : x) reduction(+ : sum) reduction(+ : bad)
  for (int i = 0; i < 20; i++) { if (!at(&x, 256)) bad++; sum += x + i; }
  std::printf("%d %d %d %d %d\n", r, bad, sum, live, (int)s.size());
  omp_destroy_allocator(al);
}
