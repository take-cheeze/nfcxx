// instantgs_ssim.c: InstantGS's loss kernel written by hand (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md).
//
// The kernel is fusedssimCUDA<TARGETS> of instantgs/training/loss.cu (github.com/jonggul2/InstantGS at e2a14b9, Apache-2.0): the
// gradient of an L1/L2 and SSIM loss with a window of three by three. A warp takes a strip of 28 columns with a halo of two on
// each side, walks down its rows two at a time, and filters along a row by taking its neighbours' values (warp shuffles) and
// down the rows by sums that it carries. Here a warp's 32 threads are arrays and a neighbour's value is an index, so nothing
// waits. The operations and their order are the kernel's: with NFCXX_CUDA_FMAD=0 on both sides the results are the compiled
// kernel's bit for bit (a product and a sum that the C compiler may fuse are written as the kernel has them).
#include "nfcxx_kernel.h"

enum { LANES = 32, HALO = 2, COLUMNS = LANES - 2 * HALO, WARPS = 2 };

typedef struct { u32 d, reciprocal; } divisor;
static inline u32 divide(u32 x, divisor by, u32 *rem) {
  const u32 q = (u32)(((u64)x * by.reciprocal) >> 32), r = x - q * by.d;
  *rem = r >= by.d ? r - by.d : r;
  return q + (r >= by.d);
}

// roll: a sum over three rows, of which the middle one counts `middle` times
static inline f32 roll(f32 *p0, f32 *p1, f32 value, f32 middle) {
  const f32 sum = *p1 + value;
  *p1 = *p0 + middle * value;
  *p0 = value;
  return sum;
}
// a neighbour's value: of the lane k further on, a lane's own where there is none (__shfl_down_sync)
#define DOWN(a, i, k) ((a)[(i) + (k) < LANES ? (i) + (k) : (i)])

static inline int ssim_block(const nfc_launch *l, const u32 *block3, const int targets) {
  const nfc_kernel *k = l->k;
  static const u32 sizes[15] = {4, 4, 4, 4, 4, 4, 8, 0, 8, 4, 4, 4, 4, 4, 8};
  if (k->nparams != 15 || l->block[0] != WARPS * LANES || l->block[1] != 1 || l->block[2] != 1) return 0;
  for (int i = 0; i < 15; i++) if (k->params[2 * i + 1] != (i == 7 ? 8u * (u32)targets : sizes[i])) return 0;
  const i32 H = NFC_LD(i32, NFC_ARG(l, 0)), W = NFC_LD(i32, NFC_ARG(l, 1)), CH = NFC_LD(i32, NFC_ARG(l, 2));
  const i32 strip_rows = NFC_LD(i32, NFC_ARG(l, 3));
  const f32 C1 = NFC_LD(f32, NFC_ARG(l, 4)), C2 = NFC_LD(f32, NFC_ARG(l, 5));
  const u32 *img1 = (const u32 *)NFC_LDP(NFC_ARG(l, 6));   // two rows of a pixel as two halves
  const u8 *img2_of = NFC_ARG(l, 7);
  u32 *dL = (u32 *)NFC_LDP(NFC_ARG(l, 8));
  const f32 lambda_l1 = NFC_LD(f32, NFC_ARG(l, 9)), lambda_dssim = NFC_LD(f32, NFC_ARG(l, 10)), lambda_l2 = NFC_LD(f32, NFC_ARG(l, 11));
  const f32 gradient_scale = NFC_LD(f32, NFC_ARG(l, 12));
  const i32 channel_groups = NFC_LD(i32, NFC_ARG(l, 13));
  const divisor strips_x = {NFC_LD(u32, NFC_ARG(l, 14)), NFC_LD(u32, NFC_ARG(l, 14) + 4)};
  const u32 z = block3[2], grid_z = l->grid[2];

  const f32 edge = 0.307801329123f, ratio = 0.384397341753f / edge;
  const f32 edge_sq = edge * edge, scaled_C2 = C2 * (1.0f / edge_sq);
  // viewOf
  const u32 views = targets == 2 ? 1u + (u32)(grid_z > (u32)channel_groups) : (u32)targets;
  i32 batch = 0;
  const u8 *img2 = NFC_LDP(img2_of);
  for (int i = 1; i < targets; i++)
    if (z >= (u32)(i * channel_groups)) { batch++; img2 = NFC_LDP(img2_of + 8 * i); }
  const i32 first_channel = (i32)z - batch * channel_groups;
  // lossWeights
  const f32 inv_count = 1.0f / (f32)(views * (u32)CH * (u32)H * (u32)W);
  const f32 w_ssim = -2.0f * lambda_dssim * inv_count * gradient_scale, w_l1 = lambda_l1 * inv_count * gradient_scale,
            w_l2 = 2.0f * lambda_l2 * inv_count * gradient_scale;
  const i32 rows2 = (H + 1) >> 1;

  for (u32 warp = 0; warp < WARPS; warp++) {
    const u32 strip = block3[0] * WARPS + warp;
    u32 strip_x;
    const i32 y0 = (i32)divide(strip, strips_x, &strip_x) * strip_rows;
    if (y0 >= H) continue;
    const i32 x0 = (i32)(strip_x * COLUMNS) - HALO;   // lane i has column x0 + i
    const i32 rows = strip_rows < ((H - y0 + 1) & ~1) ? strip_rows : ((H - y0 + 1) & ~1);
    const i32 y_begin = y0 - HALO, y_end = y0 + rows + HALO;
    for (i32 c = first_channel; c < CH; c += channel_groups) {
      const u8 *target_plane = img2 + (i64)c * H * W;
      f32 ms[5][2][LANES] = {{{0}}}, fs[3][2][LANES] = {{{0}}};
      f32 centre_x[2][LANES] = {{0}}, centre_y[2][LANES] = {{0}};
      i32 px2 = (batch * CH + c) * (rows2 * W) + (y_begin >> 1) * W + x0;
      for (i32 y = y_begin; y < y_end; y += 2, px2 += W) {
        f32 image[2][LANES], target[2][LANES];
        for (int i = 0; i < LANES; i++) {
          const i32 x = x0 + i;
          f32 im0 = 0.0f, im1 = 0.0f;
          u32 t0 = 0, t1 = 0;
          if ((u32)x < (u32)W && (u32)y < (u32)H) {
            const u32 px = img1[px2 + i];
            im0 = nfc_h2f(0, (u16)px);
            t0 = target_plane[(i64)y * W + x];
            if (y + 1 < H) {
              im1 = nfc_h2f(0, (u16)(px >> 16));
              t1 = target_plane[(i64)(y + 1) * W + x];
            }
          }
          image[0][i] = im0; image[1][i] = im1;
          // byteToNormalized
          const f32 v0 = (f32)t0, v1 = (f32)t1;
          target[0][i] = __builtin_fmaf(v0, 0x1.010102p-8f, v0 * -0x1.fdfdfep-33f);
          target[1][i] = __builtin_fmaf(v1, 0x1.010102p-8f, v1 * -0x1.fdfdfep-33f);
        }
        f32 grad[2][LANES];
        for (int o = 0; o < 2; o++) {
          const f32 *tx = image[o], *ty = target[o];
          f32 d0[LANES], d1[LANES], d2[LANES];
          for (int i = 0; i < LANES; i++) {
            const f32 x0v = tx[i], y0v = ty[i], x1v = DOWN(tx, i, 1), y1v = DOWN(ty, i, 1), x2v = DOWN(tx, i, 2), y2v = DOWN(ty, i, 2);
            const f32 ratio1 = ratio * x1v, ratio2 = ratio * y1v;
            const f32 sum_x = roll(&ms[0][0][i], &ms[0][1][i], x0v + x2v + ratio1, ratio);
            const f32 sum_xx = roll(&ms[1][0][i], &ms[1][1][i], x0v * x0v + x2v * x2v + ratio1 * x1v, ratio);
            const f32 sum_y = roll(&ms[2][0][i], &ms[2][1][i], y0v + y2v + ratio2, ratio);
            const f32 sum_yy = roll(&ms[3][0][i], &ms[3][1][i], y0v * y0v + y2v * y2v + ratio2 * y1v, ratio);
            const f32 sum_xy = roll(&ms[4][0][i], &ms[4][1][i], x0v * y0v + x2v * y2v + ratio1 * y1v, ratio);
            // ssimDerivatives
            const f32 mu1 = edge_sq * sum_x, mu2 = edge_sq * sum_y;
            const f32 sigma1_sq = sum_xx - mu1 * sum_x, sigma2_sq = sum_yy - mu2 * sum_y, sigma12 = sum_xy - mu1 * sum_y;
            const f32 C = 2.0f * mu1 * mu2 + C1, D = 2.0f * sigma12 + scaled_C2;
            const f32 A = mu1 * mu1 + mu2 * mu2 + C1, B = sigma1_sq + sigma2_sq + scaled_C2;
            const f32 inv_ab = 1.0f / (A * B);
            const f32 cd_inv_ab2 = C * D * inv_ab * inv_ab;
            const f32 dm_dmu1 = mu2 * __builtin_fmaf(edge_sq, D, -C) * inv_ab - mu1 * cd_inv_ab2 * __builtin_fmaf(edge_sq, B, -A);
            const int inside = (u32)(x0 + i + 1) < (u32)W && (u32)(y + o - 1) < (u32)H;
            d0[i] = inside ? dm_dmu1 : 0.0f;
            d1[i] = inside ? -cd_inv_ab2 * A : 0.0f;
            d2[i] = inside ? C * inv_ab : 0.0f;
          }
          for (int i = 0; i < LANES; i++) {
            const f32 f0 = roll(&fs[0][0][i], &fs[0][1][i], d0[i] + DOWN(d0, i, 2) + ratio * DOWN(d0, i, 1), ratio);
            const f32 f1 = roll(&fs[1][0][i], &fs[1][1][i], d1[i] + DOWN(d1, i, 2) + ratio * DOWN(d1, i, 1), ratio);
            const f32 f2 = roll(&fs[2][0][i], &fs[2][1][i], d2[i] + DOWN(d2, i, 2) + ratio * DOWN(d2, i, 1), ratio);
            // pixelGradient
            const f32 pix1 = centre_x[o][i], pix2 = centre_y[o][i];
            const f32 diff = pix1 - pix2;
            const f32 moments = f0 + pix1 * f1 + pix2 * f2;
            const f32 dL_dssim = nfc_fmul_rn(0, w_ssim, moments);
            const f32 dL_dssim_l1 = __builtin_fmaf(w_l1, (f32)(diff > 0.0f) - (f32)(diff < 0.0f), dL_dssim);
            grad[o][i] = __builtin_fmaf(w_l2, diff, w_l1 == 0.0f ? dL_dssim : dL_dssim_l1);
          }
          for (int i = 0; i < LANES; i++) { centre_x[o][i] = DOWN(tx, i, 2); centre_y[o][i] = DOWN(ty, i, 2); }
        }
        const i32 py = y - HALO;
        if (py >= y0)
          for (int i = 0; i < COLUMNS && x0 + i + HALO < W; i++)
            dL[px2 - W + HALO + i] = (u32)nfc_f2h_rn(0, grad[0][i]) | (u32)nfc_f2h_rn(0, py + 1 < H ? grad[1][i] : 0.0f) << 16;
      }
    }
  }
  return 1;
}

static int ssim_2(const nfc_launch *l, const u32 *b) { return ssim_block(l, b, 2); }
static int ssim_3(const nfc_launch *l, const u32 *b) { return ssim_block(l, b, 3); }
static int ssim_4(const nfc_launch *l, const u32 *b) { return ssim_block(l, b, 4); }
#define SSIM "__nfcxx_k_fusedssimCUDA_"
NFC_NATIVES({SSIM "2", ssim_2, 0, 0}, {SSIM "3", ssim_3, 0, 0}, {SSIM "4", ssim_4, 0, 0});
