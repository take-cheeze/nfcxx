// The gradient of an image loss, lambda_dssim * (1 - SSIM) + lambda_l1 * L1 + lambda_l2 * L2, with respect to the rendered image,
// as a graph: the 3 x 3 window (weights 0.3078, 0.3844, 0.3078 a side), the zero padding and the buffer layouts of InstantGS's
// hand-written loss kernel (instantgs/training/loss.cu, fusedssimCUDA). A stencil is a sum of shifted copies.
#pragma once
#include <string>

#include "nfcuop_ut.hpp"

struct SsimLoss {
  float c1 = 0.0001f, c2 = 0.0009f, l1 = 0.35f, dssim = 0.65f, l2 = 0.0f, scale = 1.0f;
};

// a moved so that element (y, x) is a[y + dy, x + dx], 0 outside; the image axes are the last two
inline nfcuop::ut::Tensor shifted(const nfcuop::ut::Tensor& a, int dy, int dx) {
  nfcuop::ut::Tensor r = a;
  const int64_t n = a.ndim();
  const int d[2] = {dy, dx};
  for (int i = 0; i < 2; i++) {
    if (!d[i]) continue;
    const int64_t ax = n - 2 + i, size = a.shape()[static_cast<size_t>(ax)];
    nfcuop::Shape before(static_cast<size_t>(n), 0), after(static_cast<size_t>(n), 0);
    (d[i] > 0 ? after : before)[static_cast<size_t>(ax)] = d[i] > 0 ? d[i] : -d[i];
    r = r.slice(ax, true, d[i] > 0 ? d[i] : 0, true, d[i] > 0 ? size : size + d[i]).pad(before, after);
  }
  return r;
}

// the window over a, divided by the square of its edge weight
inline nfcuop::ut::Tensor window(const nfcuop::ut::Tensor& a) {
  const float ratio = 0.384397341753f / 0.307801329123f;
  auto row = shifted(a, 0, -1) + shifted(a, 0, 1) + a * ratio;
  return shifted(row, -1, 0) + shifted(row, 1, 0) + row * ratio;
}

// image "image" [C, H / 2, W, 2] (the last axis: rows 2 r and 2 r + 1), target "target" [C, H, W] as Int8 (the bytes 0..255); the
// gradient has the image's layout. H is even.
inline nfcuop::ut::Tensor ssim_gradient(nfcuop::ut::Session& s, int64_t C, int64_t H, int64_t W, const SsimLoss& w) {
  using namespace nfcuop;
  auto x = s.placeholder("image", {C, H / 2, W, 2}).transpose({0, 1, 3, 2}).reshape({C, H, W});
  auto y = (s.placeholder("target", {C, H, W}, DType::Int8).astype(DType::Int32) & s.scalar(255, DType::Int32)).astype(DType::Float32) * (1.0f / 255.0f);
  const float edge = 0.307801329123f, e2 = edge * edge, c2 = w.c2 / e2, inv = w.scale / static_cast<float>(C * H * W);
  auto sx = window(x), sy = window(y);
  auto m1 = sx * e2, m2 = sy * e2;
  auto c = m1 * m2 * 2.0f + w.c1;
  auto d = (window(x * y) - m1 * sy) * 2.0f + c2;
  auto a = m1 * m1 + m2 * m2 + w.c1;
  auto b = window(x * x) - m1 * sx + (window(y * y) - m2 * sy) + c2;
  auto iab = 1.0f / (a * b);
  auto q = c * d * iab * iab;
  auto dmu = m2 * (d * e2 - c) * iab - m1 * q * (b * e2 - a);
  auto dvar = -(q * a), dcov = c * iab;
  auto diff = x - y;
  auto g = (window(dmu) + x * window(dvar) + y * window(dcov)) * (-2.0f * w.dssim * inv);
  g = g + ((diff > 0.0f).astype(DType::Float32) - (diff < 0.0f).astype(DType::Float32)) * (w.l1 * inv);
  if (w.l2 != 0.0f) g = g + diff * (2.0f * w.l2 * inv);
  return g.reshape({C, H / 2, 2, W}).transpose({0, 1, 3, 2});
}
