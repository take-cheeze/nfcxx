// sampler, sample() and gather_*: filtering and the address modes.
#include <amp.h>
#include <amp_graphics.h>
#include <cstdio>
#include <vector>
using namespace concurrency;
using namespace concurrency::graphics;

int main() {
  int bad = 0;
  auto check = [&](const char *what, int k, float got, float want) {
    if (got - want > 1e-4f || want - got > 1e-4f) {
      std::printf("%s %d: %g, want %g\n", what, k, got, want);
      bad++;
    }
  };

  const float texels[4] = {1, 2, 4, 8};  // one row
  texture<float, 1> line(extent<1>(4), texels, sizeof(texels), 32u);
  texture_view<const float, 1> lv(line);
  // positions in texels: on a center, between two, left of the first, right of the last, far right
  const float at[7] = {0.5f, 2.0f, -0.5f, 4.5f, 9.5f, -5.5f, 4.0f};
  std::vector<float> u(at, at + 7), r(7 * 8);
  array_view<const float, 1> uv(7, u);
  array_view<float, 2> out(7, 8, r);
  sampler border(filter_point, address_border, float_4(100.0f));
  sampler mirror(filter_point, address_mirror);
  sampler wrap(filter_point, address_wrap);
  sampler clamp_point(filter_point);
  sampler by_default;
  parallel_for_each(uv.extent, [=](index<1> i) restrict(amp) {
    const float c = uv[i] / 4.0f;
    out(i[0], 0) = lv.sample(by_default, c);
    out(i[0], 1) = lv.sample(clamp_point, c);
    out(i[0], 2) = lv.sample(wrap, c);
    out(i[0], 3) = lv.sample(mirror, c);
    out(i[0], 4) = lv.sample(border, c);
    out(i[0], 5) = lv.sample<filter_linear, address_wrap>(c);
    out(i[0], 6) = lv.sample<filter_point>(c);
    out(i[0], 7) = lv[index<1>(i[0] % 4)];
  });
  out.synchronize();
  const float linear[7] = {1, 3, 1, 8, 8, 1, 8};
  const float point[7] = {1, 4, 1, 8, 8, 1, 8};
  const float wrapped[7] = {1, 4, 8, 1, 2, 4, 1};  // texel floor(at) mod 4
  const float mirrored[7] = {1, 4, 1, 8, 2, 4, 8};
  const float bordered[7] = {1, 4, 100, 100, 100, 100, 100};
  const float linear_wrap[7] = {1, 3, 8, 1, 2, 4, 4.5f};
  for (int k = 0; k < 7; k++) {
    check("linear clamp", k, r[k * 8 + 0], linear[k]);
    check("point clamp", k, r[k * 8 + 1], point[k]);
    check("wrap", k, r[k * 8 + 2], wrapped[k]);
    check("mirror", k, r[k * 8 + 3], mirrored[k]);
    check("border", k, r[k * 8 + 4], bordered[k]);
    check("linear wrap", k, r[k * 8 + 5], linear_wrap[k]);
    check("template point", k, r[k * 8 + 6], point[k]);
  }

  // two dimensions, unorm channels: x goes along the columns
  const int H = 2, W = 2;
  const unsigned char rgba[H * W * 4] = {0, 0, 0, 255, 255, 0, 0, 255, 0, 255, 0, 255, 255, 255, 255, 255};
  texture<unorm_4, 2> image(extent<2>(H, W), rgba, sizeof(rgba), 8u);
  texture_view<const unorm_4, 2> iv(image);
  std::vector<float> s(4 * 3);
  array_view<float, 2> sv(3, 4, s);
  parallel_for_each(extent<1>(1), [=](index<1>) restrict(amp) {
    float_3 zero;
    sv(0, 0) = zero.x + zero.z;
    const unorm_4 mid = iv.sample(by_default, float_2(0.5f, 0.25f));  // between the two texels of row 0
    sv(0, 0) = mid.r; sv(0, 1) = mid.g; sv(0, 2) = mid.b; sv(0, 3) = mid.a;
    const unorm_4 red = iv.gather_red(by_default, float_2(0.5f, 0.5f));
    sv(1, 0) = red.x; sv(1, 1) = red.y; sv(1, 2) = red.z; sv(1, 3) = red.w;
    const unorm_4 green = iv.gather_green(float_2(0.5f, 0.5f));
    sv(2, 0) = green.x; sv(2, 1) = green.y; sv(2, 2) = green.z; sv(2, 3) = green.w;
  });
  sv.synchronize();
  const float want2[12] = {0.5f, 0, 0, 1, /* red */ 0, 1, 1, 0, /* green */ 1, 1, 0, 0};
  for (int k = 0; k < 12; k++) check("2d", k, s[k], want2[k]);

  std::printf(bad ? "sampler FAIL %d\n" : "sampler ok\n", bad);
  return bad != 0;
}
