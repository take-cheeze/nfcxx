// concurrency::array through array_views, atomics, copy.
#include <amp.h>
#include <cstdio>
#include <numeric>
#include <vector>
using namespace concurrency;

static int bad = 0;
#define CHECK(c) do { if (!(c)) { std::printf("line %d failed\n", __LINE__); bad++; } } while (0)

int main() {
  std::vector<int> in(1000);
  std::iota(in.begin(), in.end(), 0);
  array<int, 1> arr(1000, in.begin(), in.end());
  array_view<int, 1> av(arr);
  std::vector<int> stats(4, 0);
  stats[2] = 100000;
  array_view<int, 1> s(4, stats);
  parallel_for_each(av.extent, [=](index<1> i) restrict(amp) {
    atomic_fetch_add(&s[0], av[i]);
    atomic_fetch_max(&s[1], av[i]);
    atomic_fetch_min(&s[2], av[i]);
    atomic_fetch_inc(&s[3]);
    av[i] *= 2;
  });
  CHECK(s[0] == 499500 && s[1] == 999 && s[2] == 0 && s[3] == 1000);
  std::vector<int> out = arr;
  CHECK(out[7] == 14 && out[999] == 1998);
  std::vector<int> out2(1000);
  copy(arr, out2.begin());
  CHECK(out2 == out);
  array<int, 1> other(arr);
  array_view<int, 1> ov(other);
  CHECK(ov[999] == 1998);
  int threw = 0;
  try {
    parallel_for_each(extent<1>(0), [=](index<1> i) restrict(amp) { s[i] = 0; });
  } catch (const invalid_compute_domain &) { threw = 1; }
  CHECK(threw);
#ifndef AMP_CPU
  // a GPU kernel cannot reach an array captured by reference: the launch refuses it
  threw = 0;
  try {
    parallel_for_each(other.extent, [&](index<1> i) restrict(amp) { other[i] += 1; });
  } catch (const runtime_exception &) { threw = 1; }
  CHECK(threw);
#endif
  std::printf(bad ? "array_atomics FAIL %d\n" : "array_atomics ok\n", bad);
  return bad != 0;
}
