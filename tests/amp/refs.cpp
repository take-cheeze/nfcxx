// array and texture captured by reference, as AMP programs do.
#include <amp.h>
#include <amp_graphics.h>
#include <cstdio>
#include <vector>
using namespace concurrency;
using namespace concurrency::graphics;


int main() {
  int bad = 0;
  auto check = [&](const char *what, long got, long want) {
    if (got != want) {
      std::printf("%s: %ld, want %ld\n", what, got, want);
      bad++;
    }
  };
  const int H = 8, W = 16;
  std::vector<int> init(H * W);
  for (int k = 0; k < H * W; k++) init[k] = k;
  array<int, 2> a(extent<2>(H, W), init.begin());
  array<int, 2> b(H, W);
  const array<int, 2> &ca = a;
  parallel_for_each(a.extent, [=, &b, &ca](index<2> i) restrict(amp) { b[i] = 2 * ca[i] + b.extent[1]; });
  std::vector<int> out(H * W);
  copy(b, out.begin());
  check("first", out[0], W);
  check("last", out[H * W - 1], 2 * (H * W - 1) + W);

  // the same array twice, host writes between launches, a row of it, and tiles
  array<int, 2> &again = b;
  b(0, 0) = 100;
  parallel_for_each(b.extent.tile<4, 4>(), [&](tiled_index<4, 4> t) restrict(amp) { b[t] += again[t.global] + 1; });
  check("tiled", b(0, 0), 201);
  check("tiled, device data", b(H - 1, W - 1), 2 * (2 * (H * W - 1) + W) + 1);
  array<float, 1> f(4);
  parallel_for_each(f.extent, [&](index<1> i) restrict(amp) { f[i[0]] = 0.5f * (float)i[0]; });
  check("rank 1", (long)(f[3] * 2), 3);

  texture<int, 2> t(H, W);
  parallel_for_each(t.extent, [&](index<2> i) restrict(amp) { t.set(i, i[0] * 100 + i[1]); });
  check("texture written", t(3, 5), 305);
  array<int, 2> c(H, W);
  parallel_for_each(t.extent, [&](index<2> i) restrict(amp) { c[i] = t[i] + 1; });
  check("texture read", c(3, 5), 306);

  std::printf(bad ? "refs FAIL %d\n" : "refs ok\n", bad);
  return bad != 0;
}
