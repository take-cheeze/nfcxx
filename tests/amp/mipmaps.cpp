// Mipmaps, staging textures, 16-bit float texels, sections and copies between textures.
#include <amp.h>
#include <amp_graphics.h>
#include <cstdio>
#include <vector>
using namespace concurrency;
using namespace concurrency::graphics;

int main() {
  int bad = 0;
  auto check = [&](const char *what, int k, double got, double want) {
    if (got - want > 1e-5 || want - got > 1e-5) {
      std::printf("%s %d: %g, want %g\n", what, k, got, want);
      bad++;
    }
  };

  // a full chain: 8x4, 4x2, 2x1, 1x1
  texture<float, 2> mips(extent<2>(4, 8), 32u, 0u);
  check("levels", 0, mips.get_mipmap_levels(), 4);
  check("data length", 0, mips.get_data_length(), (32 + 8 + 2 + 1) * 4);
  check("level 2 extent", 0, mips.get_mipmap_extent(2)[0] * 10 + mips.get_mipmap_extent(2)[1], 12);
  for (unsigned l = 0; l < 4; l++) {
    texture_view<float, 2> level(mips, l);
    const float value = (float)(1 << l);  // 1, 2, 4, 8
    parallel_for_each(level.extent, [=](index<2> i) restrict(amp) { level.set(i, value); });
  }
  std::vector<float> all(43);
  concurrency::graphics::copy(mips, all.data(), (unsigned)(all.size() * 4));
  check("level 0", 0, all[31], 1);
  check("level 1", 0, all[32], 2);
  check("level 2", 0, all[40], 4);
  check("level 3", 0, all[42], 8);

  // a view of levels 1..3, and one of level 2 of those
  texture_view<const float, 2> whole(mips);
  texture_view<const float, 2> upper(mips, 1, 3);
  texture_view<const float, 2> third(upper, 1, 1);
  check("view extent", 0, upper.extent[1], 4);
  check("view levels", 0, upper.get_mipmap_levels(), 3);
  check("view data length", 0, upper.get_data_length(), (8 + 2 + 1) * 4);
  check("view of view", 0, third.get(index<2>(0, 1)), 4);
  std::vector<float> r(12);
  array_view<float, 1> out(12, r);
  const sampler linear;
  const sampler point(filter_point);
  parallel_for_each(extent<1>(1), [=](index<1>) restrict(amp) {
    const float_2 c(0.5f, 0.5f);
    out[0] = whole.sample(linear, c);
    out[1] = whole.sample(linear, c, 1.0f);
    out[2] = whole.sample(linear, c, 1.5f);  // halfway between levels 1 and 2
    out[3] = whole.sample(point, c, 1.4f);
    out[4] = whole.sample(point, c, 1.6f);
    out[5] = whole.sample(linear, c, 9.0f);  // clamped to the last level
    out[6] = whole.sample(linear, c, -1.0f);
    out[7] = upper.sample<filter_point>(c, 1.0f);
    out[8] = whole.get(index<2>(0, 0), 3);
    out[9] = upper.get(index<2>(1, 3));
    out[10] = upper.gather_red(c).x;
    out[11] = third.sample(linear, c, 5.0f);
  });
  out.synchronize();
  const float want[12] = {1, 2, 3, 2, 4, 8, 1, 4, 8, 2, 2, 4};
  for (int k = 0; k < 12; k++) check("lod", k, r[k], want[k]);

  // initial data for all the levels; values by iterator from one level
  const float chain[7] = {1, 2, 3, 4, 10, 20, 100};
  texture<float, 1> line(4, chain, sizeof(chain), 32u, 3u);
  std::vector<float> lv(2);
  concurrency::graphics::copy(texture_view<const float, 1>(line, 1), lv.begin());
  check("level values", 0, lv[0] * 100 + lv[1], 1020);
  lv = {7, 9};
  concurrency::graphics::copy(lv.begin(), lv.end(), texture_view<float, 1>(line, 1));
  float back[7];
  concurrency::graphics::copy(line, back, sizeof(back));
  check("set level", 0, back[4] * 1000 + back[5] * 100 + back[6] + back[3] * 10000, 4 * 10000 + 7 * 1000 + 900 + 100);
  texture<float, 1> line2(line);
  line.set(index<1>(0), 55);
  check("deep copy", 0, line2[0] * 100 + line[0], 155);
  check("deep copy levels", 0, line2.get_mipmap_levels(), 3);
  line2 = line;
  check("assign", 0, line2(0), 55);

  // too many levels are refused
  int thrown = 0;
  try {
    texture<float, 1> t(4, 32u, 4u);
  } catch (const runtime_exception &) { thrown++; }
  try {
    texture_view<float, 1> v(line, 3);
  } catch (const runtime_exception &) { thrown++; }
  check("refused", 0, thrown, 2);

  // sections, texture to texture, staging
  accelerator_view av = accelerator().get_default_view();
  std::vector<int> n(12);
  for (int k = 0; k < 12; k++) n[k] = k;
  texture<int, 2> a(extent<2>(3, 4), n.begin(), n.end());
  texture<int, 2> staging(extent<2>(3, 4), 16u, av, av);
  check("staging", 0, staging.get_associated_accelerator_view() == av, 1);
  thrown = 0;
  try {
    concurrency::graphics::copy(a, staging);  // 32 bits to 16
  } catch (const runtime_exception &) { thrown++; }
  check("formats differ", 0, thrown, 1);
  check("to staging", 0, staging(2, 3), 0);
  texture<int, 2> stage(extent<2>(3, 4), av, av);
  copy(a, stage);
  check("to staging", 1, stage(2, 3), 11);
  // unqualified, with the standard library's iterators
  copy(n.begin(), n.end(), stage);
  copy_async(n.begin(), n.end(), texture_view<int, 2>(stage)).wait();
  copy_async(stage, n.begin()).wait();
  check("unqualified", 0, n[11], 11);
  texture<int, 2> b(3, 4);
  copy_async(a, b).get();
  check("copy_async", 0, b(2, 3), 11);
  int box[4];
  concurrency::graphics::copy(b, index<2>(1, 1), extent<2>(2, 2), box, sizeof(box));
  check("section out", 0, box[0] * 1000000 + box[1] * 10000 + box[2] * 100 + box[3], 5 * 1000000 + 6 * 10000 + 9 * 100 + 10);
  std::vector<int> it(4);
  concurrency::graphics::copy(b, index<2>(0, 2), extent<2>(2, 2), it.begin());
  check("section iterator", 0, it[0] * 1000 + it[3], 2007);
  const int fill[2] = {-1, -2};
  concurrency::graphics::copy(fill, sizeof(fill), b, index<2>(2, 0), extent<2>(1, 2));
  check("section in", 0, b(2, 0) * 10 + b(2, 1) + b(2, 2) * 1000, -12 + 10 * 1000);
  concurrency::graphics::copy(it.begin(), it.end(), b, index<2>(0, 0), extent<2>(2, 2));
  check("section from iterators", 0, b(1, 1), 7);
  texture<int, 2> c(3, 4);
  concurrency::graphics::copy(a, index<2>(1, 2), c, index<2>(0, 0), extent<2>(2, 2));
  check("box", 0, c(0, 0) * 100 + c(1, 1), 611);
  a.copy_to(c);
  check("copy_to", 0, c(1, 2), 6);
  writeonly_texture_view<int, 2> wo(c);
  concurrency::graphics::copy(b, wo);
  check("to writeonly", 0, c(1, 1), 7);
  check("writeonly length", 0, wo.get_data_length(), 48);

  // rank 3: sizes halve independently, down to 1
  texture<unorm, 3> volume(2, 4, 8, 8u, 0u);
  check("3d levels", 0, volume.get_mipmap_levels(), 4);
  check("3d length", 0, volume.get_data_length(), 64 + 8 + 2 + 1);

  // 16-bit floats: exact values, rounding to even, overflow and subnormals
  texture<float, 1> half(8, 16u);
  texture_view<float, 1> hv(half);
  const float in[8] = {1.0f, -2.5f, 65504.0f, 100000.0f, 5.9604644775390625e-8f, 1.0f + 1.0f / 2048, 1.0f + 3.0f / 2048, 0.0f};
  array_view<const float, 1> inv(8, in);
  parallel_for_each(hv.extent, [=](index<1> i) restrict(amp) { hv.set(i, inv[i]); });
  unsigned short bits[8];
  concurrency::graphics::copy(half, bits, sizeof(bits));
  const unsigned short want16[8] = {0x3c00, 0xc100, 0x7bff, 0x7c00, 0x0001, 0x3c00, 0x3c02, 0};
  for (int k = 0; k < 8; k++) check("half bits", k, bits[k], want16[k]);
  std::vector<float> d(8);
  array_view<float, 1> dv(8, d);
  texture_view<const float, 1> hc(half);
  parallel_for_each(dv.extent, [=](index<1> i) restrict(amp) { dv[i] = i[0] == 3 ? 0.0f : hc[i]; });
  dv.synchronize();
  for (int k = 0; k < 3; k++) check("half value", k, d[k], in[k]);
  check("half subnormal", 0, d[4] * 16777216.0, 1);
  const unsigned short two[4] = {0x3800, 0xbc00, 0x4000, 0x0400};
  texture<float_2, 1> pair(2, two, sizeof(two), 16u);
  check("float_2 half", 0, pair[0].x * 100 + pair[0].y * 10 + pair[1].x, 50 - 10 + 2);
  check("half min normal", 0, pair[1].y * 16384.0, 1);

  // a kernel may hold a mipmapped texture by reference
  std::vector<float> top(1);
  array_view<float, 1> topv(1, top);
  parallel_for_each(topv.extent, [=, &mips](index<1> i) restrict(amp) { topv[i] = mips[index<2>(3, 7)]; });
  topv.synchronize();
  check("by reference", 0, top[0], 1);

#ifdef __NFCXX_CPPAMP__
  check("properties", 0, mips.mipmap_levels * 1000 + mips.bits_per_scalar_element + upper.data_length * 100000, 4032 + 4400000);
#endif

  std::printf(bad ? "mipmaps FAIL %d\n" : "mipmaps ok\n", bad);
  return bad != 0;
}
