// Tiled parallel_for_each: tiled_index, pad/truncate, tile_static shared by one tile, barriers and atomics on it.
#include <amp.h>
#include <cstdio>
#include <vector>
using namespace concurrency;

int main() {
  int bad = 0;
  auto check = [&](const char *what, int got, int want) {
    if (got != want) {
      std::printf("%s: %d, want %d\n", what, got, want);
      bad++;
    }
  };

  // 4x4 block averages of a 16x12 image, the sum exchanged through tile_static memory
  const int H = 16, W = 12;
  std::vector<int> in(H * W), out(H * W);
  for (int i = 0; i < H * W; i++) in[i] = i;
  array_view<const int, 2> src(H, W, in);
  array_view<int, 2> dst(H, W, out);
  dst.discard_data();
  parallel_for_each(src.extent.tile<4, 4>(), [=](tiled_index<4, 4> t) restrict(amp) {
    tile_static int cell[4][4];
    cell[t.local[0]][t.local[1]] = src[t.global];
    t.barrier.wait_with_tile_static_memory_fence();
    int sum = 0;
    for (int y = 0; y < 4; y++)
      for (int x = 0; x < 4; x++) sum += cell[y][x];
    t.barrier.wait();
    dst[t] = sum / 16 + t.tile_origin[0] * 1000 + t.tile[1] * 100000;
  });
  dst.synchronize();
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      int oy = y / 4 * 4, ox = x / 4 * 4;
      int sum = 0;
      for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) sum += (oy + j) * W + ox + i;
      check("block", out[y * W + x], sum / 16 + oy * 1000 + x / 4 * 100000);
    }

  // a second tiled kernel with its own tile_static: atomics on it, and a tile size that needs padding
  const int n = 100;
  std::vector<int> hist(128, -1);
  array_view<int, 1> h(128, hist);
  tiled_extent<32> te = extent<1>(n).tile<32>().pad();
  check("pad", te[0], 128);
  check("truncate", extent<1>(n).tile<32>().truncate()[0], 96);
  parallel_for_each(te, [=](tiled_index<32> t) restrict(amp) {
    tile_static int count;
    if (t.local[0] == 0) count = 0;
    t.barrier.wait();
    if (t.global[0] < n) atomic_fetch_add(&count, t.local[0]);
    t.barrier.wait();
    h[t.global] = count;
  });
  h.synchronize();
  const int sums[4] = {496, 496, 496, 6};  // the last tile has 4 items below n
  for (int i = 0; i < 128; i++) check("count", hist[i], sums[i / 32]);

  try {
    parallel_for_each(extent<1>(n).tile<32>(), [=](tiled_index<32> t) restrict(amp) { h[t] = 0; });
    check("indivisible extent", 0, 1);
  } catch (const invalid_compute_domain &) {
  }

  std::printf(bad ? "tiles FAIL %d\n" : "tiles ok\n", bad);
  return bad != 0;
}
