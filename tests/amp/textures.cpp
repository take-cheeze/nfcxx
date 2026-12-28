// Short vectors with swizzles, norm/unorm, and textures: packed formats, views, copies.
#include <amp.h>
#include <amp_graphics.h>
#include <cstdio>
#include <vector>
using namespace concurrency;
using namespace concurrency::graphics;

int main() {
  int bad = 0;
  auto check = [&](const char *what, double got, double want) {
    if (got - want > 1e-5 || want - got > 1e-5) {
      std::printf("%s: %g, want %g\n", what, got, want);
      bad++;
    }
  };

  // swizzles on the host
  float_4 v(1, 2, 3, 4);
  float_3 first = v.xyz;
  check("xyz", first.z, 3);
  v.zx = float_2(30, 10);
  check("zx", v.x * 100 + v.z, 1030);
  float_3 w = v.wzy * 2.f - float_3(1.f);
  check("wzy", w.x * 10000 + w.y * 100 + w.z, 7 * 10000 + 59 * 100 + 3);
  check("unorm clamps", unorm(2.f) + norm(-3.f), 0);

  const int H = 8, W = 16;
  texture<unorm_4, 2> image(H, W, 8u);
  texture_view<unorm_4, 2> out(image);
  parallel_for_each(image.extent, [=](index<2> i) restrict(amp) {
    float_2 p((float)i[1], (float)i[0]);
    float_2 c = p.xy / float_2((float)(W - 1), (float)(H - 1));
    out.set(i, unorm_4(unorm(c.x), unorm(c.y), unorm(0.25f), unorm(1.f)));
  });
  check("data length", image.get_data_length(), H * W * 4);
  std::vector<unsigned char> bytes(H * W * 4);
  concurrency::graphics::copy(image, bytes.data(), (unsigned)bytes.size());
  for (int y = 0; y < H; y++)
    for (int x = 0; x < W; x++) {
      const unsigned char *p = &bytes[(y * W + x) * 4];
      check("r", p[0], (int)(x / 15.f * 255 + 0.5f));
      check("g", p[1], (int)(y / 7.f * 255 + 0.5f));
      check("b", p[2], 64);
      check("a", p[3], 255);
    }

  // read through a const view, write a float texture and an 8-bit signed one
  texture_view<const unorm_4, 2> in(image);
  texture<float_2, 2> sums(H, W);
  texture<int, 2> small(H, W, 8u);
  texture_view<float_2, 2> sv(sums);
  texture_view<int, 2> iv(small);
  parallel_for_each(in.extent, [=](index<2> i) restrict(amp) {
    unorm_4 c = in[i];
    sv.set(i, float_2(c.r + c.g, c.a));
    iv.set(i, (i[1] - 8) * 40);
  });
  std::vector<float_2> f(H * W);
  concurrency::graphics::copy(sums, f.begin());
  std::vector<int> n(H * W);
  concurrency::graphics::copy(small, n.begin());
  check("sum", f[1 * W + 3].x, bytes[(W + 3) * 4] / 255.0 + bytes[(W + 3) * 4 + 1] / 255.0);
  check("alpha", f[5].y, 1);
  check("int8 low clamp", n[0], -128);
  check("int8", n[9], 40);
  check("int8 high clamp", n[15], 127);

  // a texture from bytes, rank 1
  const unsigned short raw[4] = {0, 0x7fff, 0x8001, 0xffff};
  texture<norm, 1> t1(extent<1>(4), raw, sizeof(raw), 16u);
  check("snorm16", t1[1] + t1[2] * 10, 1 - 10);
  check("snorm16 -1/32767", t1[3] * 32767, -1);

  std::printf(bad ? "textures FAIL %d\n" : "textures ok\n", bad);
  return bad != 0;
}
