// The example of nanoha's README, and a 2D kernel with a restrict(cpu, amp) helper.
#include <amp.h>
#include <amp_math.h>
#include <cstdio>
#include <vector>
using namespace concurrency;

static float sq(float v) restrict(cpu, amp) { return v * v; }

int main() {
  std::vector<float> x(1024, 1.0f), y(1024, 2.0f);
  array_view<const float, 1> xv(1024, x);
  array_view<float, 1> yv(1024, y);
  parallel_for_each(yv.extent, [=](index<1> i) restrict(amp) { yv[i] += 3.0f * xv[i]; });
  yv.synchronize();
  int bad = 0;
  for (float v : y) bad += v != 5.0f;

  std::vector<float> a(12), b(12);
  for (int i = 0; i < 12; i++) a[i] = (float)i;
  array_view<const float, 2> av(3, 4, a);
  array_view<float, 2> bv(3, 4, b);
  bv.discard_data();
  parallel_for_each(bv.extent, [=](index<2> i) restrict(amp) { bv[i] = sq(av[i]) + (float)i[0] + fast_math::sqrtf(4.0f); });
  // no synchronize: a host access through the view reads the result
  for (int i = 0; i < 12; i++) bad += bv(i / 4, i % 4) != (float)(i * i + i / 4 + 2);
  std::printf(bad ? "saxpy FAIL %d\n" : "saxpy ok\n", bad);
  return bad != 0;
}
