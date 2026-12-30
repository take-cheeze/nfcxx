// InstantGS's preprocessAndStepCUDA (rasterizer/backward_step.cu, training/adam.cuh) written by hand for a processor
// (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md). The kernel has a thread for a Gaussian: it turns the gradients of the projected
// Gaussian into those of its mean, scale, rotation, opacity and colours and takes an Adam step for each, whose moments are kept in
// 8 bits with an exponent for each 32 Gaussians. The 32 are a warp, and the exponent is a maximum over the warp: 72 operations of
// the warp for a thread at the third degree of the colours. Here the 32 Gaussians of a warp are arrays, a maximum is a loop over
// them, and nothing waits for another thread.
//
// Each step is the kernel's, in its order, and each float operation is one of the kernel's. So the results are the compiled
// kernel's where a product and a sum are not fused (NFCXX_CUDA_FMAD=0 for both); where they are, the two compilations fuse
// different pairs and the results differ in the last place.
#include "nfcxx_kernel.h"

enum { LANES = 32, THREADS = 128, VIEWS = 4, SH_VALUES = 45, SH_ROWS = 47, STATE_ROWS = 16, STREAM_DC = 72, STREAM_XYZ = 64,
       STREAM_OPACITY = 80, STREAM_SCALE = 88, STREAM_ROTATION = 96, STREAM_SH_ROOT = 0, STREAM_SH_REST = 128 };

typedef struct { f32 x, y, z; } v3;
typedef struct { f32 x, y, z, w; } v4;
typedef struct { v3 c[3]; } m3;   // by column, then row

typedef struct {
  int P, degree, B;
  const f32 *means, *scales, *rotations, *intr, *view, *campos, *grads, *abs_grads, *dopacity, *entropy_rcp;
  const u32 *vis, *clamped;
  const i8 *sh_rest;
  i32 image[VIEWS];
  i8 *sh_param; u32 *sh_state; i8 *sh_exp;                     // the colours' Adam state (ShAdamState)
  int sh_count;
  f32 sh_beta1, sh_beta2, sh_eps;
  f32 *xyz_param, *dc_param, *op_param, *sc_param, *rot_param;   // AdamStep
  u16 *xyz_mom, *op_mom, *sc_mom, *rot_mom, *ema_opacity, *ema_scaling;
  i8 *xyz_exp, *dc_exp, *op_exp, *sc_exp, *rot_exp;
  u32 *dc_state;
  u8 *stats;
  int sparse;
  f32 opacity_raw_lr, entropy_weight, cutoff, limit, xyz_step, dc_step, opacity_step, reg_lr, reg_coef, scale_step, rotation_step, beta1, beta2, eps,
      ibc2, sh_step, ema_weight;
  u32 adam_step;
} step_t;

static f32 e4m3_f[256];   // an e4m3 byte as a float (through the half that the kernel makes of it)
static void begin(const nfc_launch *l) {
  (void)l;
  static int ready;
  if (ready) return;
  for (u32 i = 0; i < 256; i++) e4m3_f[i] = nfc_h2f(0, (u16)nfc_e4m3_h(i));
  ready = 1;
}

// ---- the kernel's small functions
#define LOG2E 1.4426950408889634f
static inline f32 rcp(f32 x) { return 1.0f / x; }
static inline f32 rsqrt(f32 x) { return 1.0f / __builtin_sqrtf(x); }
static inline f32 exp_approx(f32 x) { return __builtin_exp2f(x * LOG2E); }
static inline f32 sigmoid(f32 x) { return rcp(1.0f + exp_approx(-x)); }
static inline f32 fma_rn(f32 a, f32 b, f32 c) { return __builtin_fmaf(a, b, c); }
static inline f32 pow2(int e) { return nfc_f32_of((u32)((127 + e) << 23)); }
static inline u32 abs_bits(f32 x) { return nfc_u32_of(x) & 0x7fffffffu; }
static inline int block_exponent(u32 bits) {   // of the largest magnitude of a block, as a float's bits
  const int e = (int)(bits >> 23) - 127, r = (bits & 0x7fffffu) <= 0x600000u ? e - 8 : e - 7;
  return r > -126 ? r : -126;
}
static inline int sh_rest_exponent(u32 bits) {
  const int e = (int)(bits >> 23) - 127, r = (bits & 0x7fffffu) <= 0x7e0000u ? e - 6 : e - 5;
  return r > -126 ? r : -126;
}
static inline int exponent_byte(u32 word, int c) { const int s = (i8)(u8)(word >> (8 * c)); return s > -126 ? s : -126; }
static inline u32 pack_exponents(int a, int b, int c, int d) {
  return (u32)(a & 0xff) | (u32)(b & 0xff) << 8 | (u32)(c & 0xff) << 16 | (u32)(d & 0xff) << 24;
}
static inline f32 sh_rest_scale(u32 word, int k) { return pow2((i8)(u8)(word >> (8 * k))); }
static inline u32 pcg_hash(u32 x) {
  const u32 state = x * 747796405u + 2891336453u, word = ((state >> ((state >> 28) + 4u)) ^ state) * 277803737u;
  return (word >> 22) ^ word;
}
// roundingUniform without the hash of the step, which is the launch's
static inline f32 uniform(u32 step_hash, u32 stream, u32 gaussian) {
  return (f32)((step_hash + gaussian * 2882110345u + stream * 2360945575u) >> 8) * 5.9604644775390625e-8f;
}
static inline f32 round_stochastic(f32 y, f32 u) {   // roundStochasticNonNegative
  const int b = (int)(nfc_u32_of(y) >> 23) - 127, e = b > -6 ? b : -6;
  const f32 q = __builtin_fminf(nfc_floorf(0, nfc_ffma_rm(0, y, pow2(3 - e), u)) * pow2(e - 3), 448.0f);
  return y > 0.0f ? __builtin_fmaxf(q, 0.001953125f) : q;
}
static inline u32 e4m3_of(f32 f) {   // cuda_fp8.h's e4m3 of a float: to the nearest, ties to even, at most 448
  const u32 u = nfc_u32_of(f), sign = (u >> 24) & 0x80u, a = u & 0x7fffffffu;
  const f32 af = nfc_f32_of(a);
  u32 r;
  if (a > 0x7f800000u) r = 0x7fu;
  else if (af >= 448.0f) r = 0x7eu;
  else if (af < 0.015625f) { const f32 t = af * 512.0f, q = (t + 8388608.0f) - 8388608.0f; r = nfc_f2u32((f64)q); }
  else {
    const u32 m = a & 0x7fffffu, rem = m & 0xfffffu;
    r = (((a >> 23) - 120u) << 3) | (m >> 20);
    if (rem > 0x80000u || (rem == 0x80000u && (r & 1u))) r += 1u;
    if (r > 0x7eu) r = 0x7eu;
  }
  return (r | sign) & 0xffu;
}
static inline u32 quantize_pair(f32 x, f32 y) { return e4m3_of(x) | e4m3_of(y) << 8; }
static inline f32 penalty(f32 raw, f32 raw_lr, f32 gradient, f32 inv_denominator, f32 limit) {   // applyPenalty
  return raw - raw_lr * __builtin_fminf(__builtin_fmaxf(gradient * inv_denominator, -limit), limit);
}
static inline v3 v3_add(v3 a, v3 b) { return (v3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline v3 v3_sub(v3 a, v3 b) { return (v3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline v3 v3_mul(v3 a, v3 b) { return (v3){a.x * b.x, a.y * b.y, a.z * b.z}; }
static inline v3 v3_scale(v3 v, f32 s) { return (v3){v.x * s, v.y * s, v.z * s}; }   // vec3 * float
static inline v3 scale_v3(f32 s, v3 v) { return (v3){s * v.x, s * v.y, s * v.z}; }   // float * vec3
static inline f32 dot3(v3 a, v3 b) { const v3 p = v3_mul(a, b); return p.x + p.y + p.z; }
static inline f32 v3_at(v3 v, int i) { return i == 1 ? v.y : i == 2 ? v.z : v.x; }

// ---- the colours' basis (common/gaussian.cuh): a direction and its products
typedef struct { f32 x, y, z, xx, yy, zz, xy, yz, xz; } dir_t;
static inline dir_t dir_of(v3 d) { return (dir_t){d.x, d.y, d.z, d.x * d.x, d.y * d.y, d.z * d.z, d.x * d.y, d.y * d.z, d.x * d.z}; }
#define SH_C0 0.28209479177387814f
#define SH_C1 0.4886025119029199f
static const f32 SH_C2[] = {1.0925484305920792f, -1.0925484305920792f, 0.31539156525252005f, -1.0925484305920792f, 0.5462742152960396f};
static const f32 SH_C3[] = {-0.5900435899266435f, 2.890611442640554f, -0.4570457994644658f, 0.3731763325901154f, -0.4570457994644658f,
                            1.445305721320277f, -0.5900435899266435f};
NFC_INLINE f32 basis(int k, const dir_t *d) {   // shRestBasis<false>
  switch (k) {
    case 0: return SH_C1 * -d->y;
    case 1: return SH_C1 * d->z;
    case 2: return SH_C1 * -d->x;
    case 3: return SH_C2[0] * d->xy;
    case 4: return SH_C2[1] * d->yz;
    case 5: return SH_C2[2] * (2.0f * d->zz - d->xx - d->yy);
    case 6: return SH_C2[3] * d->xz;
    case 7: return SH_C2[4] * (d->xx - d->yy);
    case 8: return SH_C3[0] * (d->y * (3.0f * d->xx - d->yy));
    case 9: return SH_C3[1] * (d->xy * d->z);
    case 10: return SH_C3[2] * (d->y * (4.0f * d->zz - d->xx - d->yy));
    case 11: return SH_C3[3] * (d->z * (2.0f * d->zz - 3.0f * d->xx - 3.0f * d->yy));
    case 12: return SH_C3[4] * (d->x * (4.0f * d->zz - d->xx - d->yy));
    case 13: return SH_C3[5] * (d->z * (d->xx - d->yy));
    default: return SH_C3[6] * (d->x * (d->xx - 3.0f * d->yy));
  }
}
static inline v3 basis_gradient(int k, const dir_t *d) {   // shRestBasis<true>
  switch (k) {
    case 0: return scale_v3(SH_C1, (v3){0.0f, -1.0f, 0.0f});
    case 1: return scale_v3(SH_C1, (v3){0.0f, 0.0f, 1.0f});
    case 2: return scale_v3(SH_C1, (v3){-1.0f, 0.0f, 0.0f});
    case 3: return scale_v3(SH_C2[0], (v3){d->y, d->x, 0.0f});
    case 4: return scale_v3(SH_C2[1], (v3){0.0f, d->z, d->y});
    case 5: return scale_v3(SH_C2[2], (v3){-2.0f * d->x, -2.0f * d->y, 4.0f * d->z});
    case 6: return scale_v3(SH_C2[3], (v3){d->z, 0.0f, d->x});
    case 7: return scale_v3(SH_C2[4], (v3){2.0f * d->x, -2.0f * d->y, 0.0f});
    case 8: return scale_v3(SH_C3[0], (v3){6.0f * d->xy, 3.0f * (d->xx - d->yy), 0.0f});
    case 9: return scale_v3(SH_C3[1], (v3){d->yz, d->xz, d->xy});
    case 10: return scale_v3(SH_C3[2], (v3){-2.0f * d->xy, 4.0f * d->zz - d->xx - 3.0f * d->yy, 8.0f * d->yz});
    case 11: return scale_v3(SH_C3[3], (v3){-6.0f * d->xz, -6.0f * d->yz, 3.0f * (2.0f * d->zz - d->xx - d->yy)});
    case 12: return scale_v3(SH_C3[4], (v3){4.0f * d->zz - 3.0f * d->xx - d->yy, -2.0f * d->xy, 8.0f * d->xz});
    case 13: return scale_v3(SH_C3[5], (v3){2.0f * d->xz, -2.0f * d->yz, d->xx - d->yy});
    default: return scale_v3(SH_C3[6], (v3){3.0f * (d->xx - d->yy), -6.0f * d->xy, 0.0f});
  }
}

// ---- a Gaussian's covariance (common/gaussian.cuh, rasterizer/projection.cuh)
static inline m3 quat_to_rotation(v4 q) {
  const f32 r = q.x, x = q.y, y = q.z, z = q.w;
  const f32 xy0 = 2.f * (x * y - r * z), xy1 = 2.f * (x * y + r * z);
  const f32 xz0 = 2.f * (x * z - r * y), xz1 = 2.f * (x * z + r * y);
  const f32 yz0 = 2.f * (y * z - r * x), yz1 = 2.f * (y * z + r * x);
  const v3 diagonal = {1.f - 2.f * (y * y + z * z), 1.f - 2.f * (x * x + z * z), 1.f - 2.f * (x * x + y * y)};
  return (m3){{{diagonal.x, xy0, xz1}, {xy1, diagonal.y, yz0}, {xz0, yz1, diagonal.z}}};
}
static inline v3 project_axis(v3 scale, const m3 *R, v3 axis) {
  return v3_mul(scale, v3_add(v3_add(v3_scale(R->c[0], axis.x), v3_scale(R->c[1], axis.y)), v3_scale(R->c[2], axis.z)));
}
static inline f32 inverse_diagonal_numerator(f32 opposite_diag, f32 mixed, f32 determinant_residual, f32 direct_grad, f32 off_diag_grad,
                                             f32 opposite_grad) {
  const f32 direct = -opposite_diag * opposite_diag * direct_grad, coupling = mixed * off_diag_grad;
  return (direct + coupling) + determinant_residual * opposite_grad;
}
// computeCov2DBackward: one view's gradient of the mean; the gradient of the scaled rotation is added to gsr
static inline v3 cov2d_backward(v3 mean, v3 scale, const m3 *R, const f32 *in, const f32 *vm, const f32 *record, f32 g2x, f32 g2y, m3 *gsr) {
  const f32 limx = in[0], limy = in[1], h_x = in[2], h_y = in[3], inv_tan_fovx = in[4], inv_tan_fovy = in[5];
  const v3 dL_dconic = {record[2], record[3], record[4]};
  const v3 mv = {(vm[0] * mean.x + vm[4] * mean.y + vm[8] * mean.z) + vm[12], (vm[1] * mean.x + vm[5] * mean.y + vm[9] * mean.z) + vm[13],
                 (vm[2] * mean.x + vm[6] * mean.y + vm[10] * mean.z) + vm[14]};
  const f32 inv_tz = rcp(mv.z);
  const f32 rx = mv.x * inv_tz, ry = mv.y * inv_tz;
  const f32 cx = __builtin_fminf(limx, __builtin_fmaxf(-limx, rx)), cy = __builtin_fminf(limy, __builtin_fmaxf(-limy, ry));
  const v3 t = {cx * mv.z, cy * mv.z, mv.z};
  const f32 x_grad_mul = (rx < -limx || rx > limx) ? 0.0f : 1.0f, y_grad_mul = (ry < -limy || ry > limy) ? 0.0f : 1.0f;
  // projectCov
  const f32 J00 = h_x * inv_tz, J02 = -(h_x * t.x) * (inv_tz * inv_tz), J11 = h_y * inv_tz, J12 = -(h_y * t.y) * (inv_tz * inv_tz);
  const v3 T0 = {vm[0] * J00 + vm[2] * J02, vm[4] * J00 + vm[6] * J02, vm[8] * J00 + vm[10] * J02};
  const v3 T1 = {vm[1] * J11 + vm[2] * J12, vm[5] * J11 + vm[6] * J12, vm[9] * J11 + vm[10] * J12};
  const v3 u0 = project_axis(scale, R, T0), u1 = project_axis(scale, R, T1);
  const v3 cov = {dot3(u0, u0), dot3(u0, u1), dot3(u1, u1)};
  const f32 a = cov.x + 0.1f, b = cov.y, c = cov.z + 0.1f;
  const f32 denom = a * c - b * b;
  const f32 denom2inv = rcp((denom * denom) + 0.0000001f);
  f32 dL_da = 0.0f, dL_db = 0.0f, dL_dc = 0.0f;
  if (denom2inv != 0.0f) {
    const f32 determinant_residual = denom - a * c;
    dL_da = denom2inv * inverse_diagonal_numerator(c, 2 * b * c, determinant_residual, dL_dconic.x, dL_dconic.y, dL_dconic.z);
    dL_dc = denom2inv * inverse_diagonal_numerator(a, 2 * a * b, determinant_residual, dL_dconic.z, dL_dconic.y, dL_dconic.x);
    const f32 cross_from_x = b * c * dL_dconic.x, cross_from_z = a * b * dL_dconic.z, cross_from_y = (denom + 2 * b * b) * dL_dconic.y;
    dL_db = (denom2inv * 2) * ((cross_from_x - cross_from_y) + cross_from_z);
  }
  const v3 dL_du0 = v3_add(scale_v3(2.0f * dL_da, u0), scale_v3(dL_db, u1));
  const v3 dL_du1 = v3_add(scale_v3(2.0f * dL_dc, u1), scale_v3(dL_db, u0));
  for (int k = 0; k < 3; k++) {
    gsr->c[k] = v3_add(gsr->c[k], v3_scale(dL_du0, v3_at(T0, k)));
    gsr->c[k] = v3_add(gsr->c[k], v3_scale(dL_du1, v3_at(T1, k)));
  }
  const v3 depth_axis = project_axis(scale, R, (v3){vm[2], vm[6], vm[10]});
  const f32 dL_dJ02 = dot3(depth_axis, dL_du0), dL_dJ12 = dot3(depth_axis, dL_du1);
  const f32 inv_tz2 = inv_tz * inv_tz;
  const f32 gx = g2x * inv_tan_fovx, gy = g2y * inv_tan_fovy;
  const f32 dL_dtx = x_grad_mul * -h_x * inv_tz2 * dL_dJ02 + gx * inv_tz;
  const f32 dL_dty = y_grad_mul * -h_y * inv_tz2 * dL_dJ12 + gy * inv_tz;
  const f32 radial = cov.x * dL_da + cov.y * dL_db + cov.z * dL_dc;
  const f32 dL_dtz = -2.0f * inv_tz * radial - (rx * dL_dtx + ry * dL_dty);
  return (v3){vm[0] * dL_dtx + vm[1] * dL_dty + vm[2] * dL_dtz, vm[4] * dL_dtx + vm[5] * dL_dty + vm[6] * dL_dtz,
              vm[8] * dL_dtx + vm[9] * dL_dty + vm[10] * dL_dtz};
}
static inline v4 quat_to_rotation_backward(v4 q, const m3 *g) {   // g by column, then row: the transposed gradient
  const f32 twice_r = 2.f * q.x;
  const v3 twice_axis = {2.f * q.y, 2.f * q.z, 2.f * q.w};
  const f32 symmetric_xy = g->c[1].x + g->c[0].y, symmetric_xz = g->c[2].x + g->c[0].z, symmetric_yz = g->c[1].z + g->c[2].y;
  const f32 skew_xy = g->c[0].y - g->c[1].x, skew_xz = g->c[2].x - g->c[0].z, skew_yz = g->c[1].z - g->c[2].y;
  return (v4){twice_axis.z * skew_xy + twice_axis.y * skew_xz + twice_axis.x * skew_yz,
              twice_axis.y * symmetric_xy + twice_axis.z * symmetric_xz + twice_r * skew_yz - 4.f * q.y * (g->c[2].z + g->c[1].y),
              twice_axis.x * symmetric_xy + twice_r * skew_xz + twice_axis.z * symmetric_yz - 4.f * q.z * (g->c[2].z + g->c[0].x),
              twice_r * skew_xy + twice_axis.x * symmetric_xz + twice_axis.y * symmetric_yz - 4.f * q.w * (g->c[1].y + g->c[0].x)};
}

// opacityEntropy: its gradient; *applies when the Gaussian's opacity takes it
static inline f32 opacity_entropy(const step_t *s, f32 p, f32 raw, u32 views, bool *applies) {
  f32 inverse_counts = 0.0f;
  for (int v = 0; v < s->B; v++) {
    const f32 reciprocal = s->entropy_rcp && (views >> v & 1u) ? s->entropy_rcp[v] : 0.0f;
    if (reciprocal > 0.0f) inverse_counts += reciprocal;
  }
  *applies = false;
  if (inverse_counts > 0.0f && !(p <= s->cutoff || p >= 1.0f - s->cutoff)) {
    *applies = true;
    return s->entropy_weight * inverse_counts * (p * (1.0f - p) * -raw);
  }
  return 0.0f;
}

// ---- Adam (training/adam.cuh)
// mainAdamStepWarpGaussians: the elements of a warp's Gaussians, C for each. grad has an element's gradient, entropy (or null) a
// Gaussian's penalty of its opacity, ema (or null) the residuals that follow the parameter.
static void main_adam(const step_t *s, f32 *param, u16 *moments, i8 *exponents, int idx0, const int C, const f32 *grad, u32 update_mask,
                      f32 step_size, u32 stream, const f32 *entropy, u16 *ema, bool scale_dar, u32 step_hash) {
  if (!update_mask) return;
  const int left = s->P - idx0, elements = (left > LANES ? LANES : left < 0 ? 0 : left) * C, n = LANES * C;
  u8 *const rec = (u8 *)exponents + (i64)idx0 / LANES * 8;
  const u32 rec_x = NFC_LD(u32, rec), rec_y = NFC_LD(u32, rec + 4);
  f32 *const par = param + (i64)idx0 * C;
  u16 *const mom = moments + (i64)idx0 * C;
  f32 moment1[LANES * 4], root[LANES * 4];
  u16 old_word[LANES * 4];
  const f32 one_beta1 = 1.0f - s->beta1, one_beta2 = 1.0f - s->beta2;
  for (int i = 0; i < n; i++) {
    const bool live = i < elements, update = live && (update_mask >> (i / C) & 1u);
    const u32 word = live ? mom[i] : 0u;
    const int k = i % C;
    old_word[i] = (u16)word;
    f32 m1 = e4m3_f[word & 0xffu] * pow2(exponent_byte(rec_x, k)), rt = e4m3_f[word >> 8] * pow2(exponent_byte(rec_y, k));
    if (update) {
      const f32 old_raw = par[i], g = grad[i];
      m1 = fma_rn(one_beta1, g, m1 * s->beta1);
      const f32 moment2 = rt * rt;
      rt = __builtin_sqrtf(fma_rn(one_beta2, g * g, moment2 * s->beta2));
      // adamStepParam
      const f32 inv_denominator = rcp(fma_rn(rt, s->ibc2, s->eps));
      f32 new_raw = old_raw - (step_size * m1) * inv_denominator;
      if (scale_dar && s->reg_coef != 0.0f) new_raw = penalty(new_raw, s->reg_lr, s->reg_coef * exp_approx(old_raw), inv_denominator, s->limit);
      const f32 opacity_entropy = entropy ? entropy[i] : 0.0f;
      if (opacity_entropy != 0.0f) new_raw = penalty(new_raw, s->opacity_raw_lr, opacity_entropy, inv_denominator, s->limit);
      if (nfc_u32_of(new_raw) != nfc_u32_of(old_raw)) par[i] = new_raw;
      if (ema) {
        u16 *const residual = ema + (i64)idx0 * C + i;
        *residual = nfc_f2h_rn(0, __builtin_fmaf(-(new_raw - old_raw), s->ema_weight, nfc_h2f(0, *residual)));
      }
    }
    moment1[i] = m1;
    root[i] = rt;
  }
  // adamQuantizeAndStore: a component's exponents from the largest of the warp, each thread's own largest first
  u32 m1_bits[4] = {0, 0, 0, 0}, root_bits[4] = {0, 0, 0, 0};
  for (int lane = 0; lane < LANES; lane++) {
    f32 m1_max[4] = {0.0f, 0.0f, 0.0f, 0.0f}, root_max[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    for (int i = lane; i < elements; i += LANES) {
      const int k = i % C;
      m1_max[k] = __builtin_fmaxf(m1_max[k], __builtin_fabsf(moment1[i]));
      root_max[k] = __builtin_fmaxf(root_max[k], root[i]);
    }
    for (int k = 0; k < C; k++) {
      const u32 a = nfc_u32_of(m1_max[k]), b = nfc_u32_of(root_max[k]);
      if (a > m1_bits[k]) m1_bits[k] = a;
      if (b > root_bits[k]) root_bits[k] = b;
    }
  }
  int m1_exponents[4] = {0, 0, 0, 0}, root_exponents[4] = {0, 0, 0, 0};
  f32 m1_scale[4], root_scale[4];
  for (int k = 0; k < C; k++) {
    m1_exponents[k] = block_exponent(m1_bits[k]);
    root_exponents[k] = block_exponent(root_bits[k]);
    m1_scale[k] = pow2(-m1_exponents[k]);
    root_scale[k] = pow2(-root_exponents[k]);
  }
  for (int i = 0; i < elements; i++) {
    const int k = i % C;
    const f32 root_scaled = round_stochastic(root[i] * root_scale[k], uniform(step_hash, stream + (u32)k, (u32)(idx0 + i / C)));
    const u16 word = (u16)(quantize_pair(moment1[i] * m1_scale[k], root_scaled) & 0xffffu);
    if (word != old_word[i]) mom[i] = word;
  }
  const u32 next_x = pack_exponents(m1_exponents[0], m1_exponents[1], m1_exponents[2], m1_exponents[3]),
            next_y = pack_exponents(root_exponents[0], root_exponents[1], root_exponents[2], root_exponents[3]);
  if (next_x != rec_x || next_y != rec_y) { NFC_ST(u32, rec, next_x); NFC_ST(u32, rec + 4, next_y); }
}

// sharedSecondMomentStep for the 32 Gaussians of a warp: three first moments and one root in a word (words[lane]; old has what
// was read, 0 for a Gaussian that is not live), their four exponents in `exponents`. g has a row of 32 gradients for each of the
// three. param (or null) has three parameters for a Gaussian, which take the step. delta gets the step of each. The result is
// the next exponents.
static u32 shared_step(f32 *param, u32 *words, const u32 *old, u32 exponents, f32 (*g)[LANES], u32 live_mask, u32 update_mask, f32 beta1,
                       f32 beta2, f32 moment2_weight, f32 eps, f32 step_size, f32 ibc2, u32 step_hash, int idx0, u32 stream, f32 (*delta)[3]) {
  f32 root[LANES], stored[LANES][3];
  u32 root_bits = 0, m1_bits[3] = {0, 0, 0};
  const f32 scale[4] = {pow2(exponent_byte(exponents, 0)), pow2(exponent_byte(exponents, 1)), pow2(exponent_byte(exponents, 2)),
                        pow2(exponent_byte(exponents, 3))};
  const f32 one_beta1 = 1.0f - beta1;
  for (int l = 0; l < LANES; l++) {
    const bool live = live_mask >> l & 1u, update = update_mask >> l & 1u;
    const u32 word = old[l];
    const f32 old_value[4] = {e4m3_f[word & 0xffu] * scale[0], e4m3_f[word >> 8 & 0xffu] * scale[1], e4m3_f[word >> 16 & 0xffu] * scale[2],
                              e4m3_f[word >> 24] * scale[3]};
    const f32 square_sum = fma_rn(g[2][l], g[2][l], fma_rn(g[1][l], g[1][l], g[0][l] * g[0][l]));
    const f32 rt = update ? __builtin_sqrtf(fma_rn(moment2_weight, square_sum, (old_value[3] * old_value[3]) * beta2)) : old_value[3];
    const f32 inv_denominator = rcp(fma_rn(rt, ibc2, eps));
    root[l] = rt;
    if (live && abs_bits(rt) > root_bits) root_bits = abs_bits(rt);
    for (int k = 0; k < 3; k++) {
      const f32 next_m1 = fma_rn(one_beta1, g[k][l], old_value[k] * beta1);
      delta[l][k] = update ? (step_size * next_m1) * inv_denominator : 0.0f;
      if (param && live && update) {
        const f32 old_param = param[3 * l + k], x = old_param - delta[l][k];
        if (nfc_u32_of(x) != nfc_u32_of(old_param)) param[3 * l + k] = x;
      }
      stored[l][k] = update ? next_m1 : old_value[k];
      if (live && abs_bits(stored[l][k]) > m1_bits[k]) m1_bits[k] = abs_bits(stored[l][k]);
    }
  }
  const int root_exponent = block_exponent(root_bits);
  const int m1_exponent[3] = {block_exponent(m1_bits[0]), block_exponent(m1_bits[1]), block_exponent(m1_bits[2])};
  const f32 root_scale = pow2(-root_exponent), m1_scale[3] = {pow2(-m1_exponent[0]), pow2(-m1_exponent[1]), pow2(-m1_exponent[2])};
  for (int l = 0; l < LANES; l++) {
    if (!(live_mask >> l & 1u)) continue;   // the rest of a Gaussian that is not live changes nothing
    const f32 root_scaled = round_stochastic(root[l] * root_scale, uniform(step_hash, stream, (u32)(idx0 + l)));
    const u32 next = quantize_pair(stored[l][0] * m1_scale[0], stored[l][1] * m1_scale[1]) | quantize_pair(stored[l][2] * m1_scale[2], root_scaled) << 16;
    if (next != old[l]) words[l] = next;
  }
  return pack_exponents(m1_exponent[0], m1_exponent[1], m1_exponent[2], root_exponent);
}

// ---- shRestGradient for a warp: the sum over the views of a coefficient's basis times the view's colour gradient, for the
// Gaussians that take the step for the view. On a Hexagon DSP the 32 Gaussians are a vector of floats: its products, sums and
// differences round as the processor's do (measured against this file's loops: the same bits), and it has no fused ones.
#ifdef __HVX__
#include <hexagon_types.h>
#include <hvx_hexagon_protos.h>
#define ROW_ALIGN __attribute__((aligned(128)))
#else
#define ROW_ALIGN
#endif
typedef struct { f32 d[9][LANES], g[3][LANES]; u32 on[LANES]; } ROW_ALIGN rows_t;   // d: x, y, z, xx, yy, zz, xy, yz, xz
#ifdef __HVX__
typedef HVX_Vector fv;
static inline fv fv_set(f32 x) { return Q6_V_vsplat_R((i32)nfc_u32_of(x)); }
static inline fv fv_mul(fv a, fv b) { return Q6_Vsf_vmpy_VsfVsf(a, b); }
static inline fv fv_sub(fv a, fv b) { return Q6_Vsf_vsub_VsfVsf(a, b); }
static inline fv fv_neg(fv a) { return Q6_V_vxor_VV(a, Q6_V_vsplat_R((i32)0x80000000u)); }
static inline fv basis_rows(int k, const rows_t *r) {   // basis(), a row at a time
  const fv *const d = (const fv *)r->d;
  enum { X, Y, Z, XX, YY, ZZ, XY, YZ, XZ };
  switch (k) {
    case 0: return fv_mul(fv_set(SH_C1), fv_neg(d[Y]));
    case 1: return fv_mul(fv_set(SH_C1), d[Z]);
    case 2: return fv_mul(fv_set(SH_C1), fv_neg(d[X]));
    case 3: return fv_mul(fv_set(SH_C2[0]), d[XY]);
    case 4: return fv_mul(fv_set(SH_C2[1]), d[YZ]);
    case 5: return fv_mul(fv_set(SH_C2[2]), fv_sub(fv_sub(fv_mul(fv_set(2.0f), d[ZZ]), d[XX]), d[YY]));
    case 6: return fv_mul(fv_set(SH_C2[3]), d[XZ]);
    case 7: return fv_mul(fv_set(SH_C2[4]), fv_sub(d[XX], d[YY]));
    case 8: return fv_mul(fv_set(SH_C3[0]), fv_mul(d[Y], fv_sub(fv_mul(fv_set(3.0f), d[XX]), d[YY])));
    case 9: return fv_mul(fv_set(SH_C3[1]), fv_mul(d[XY], d[Z]));
    case 10: return fv_mul(fv_set(SH_C3[2]), fv_mul(d[Y], fv_sub(fv_sub(fv_mul(fv_set(4.0f), d[ZZ]), d[XX]), d[YY])));
    case 11: return fv_mul(fv_set(SH_C3[3]), fv_mul(d[Z], fv_sub(fv_sub(fv_mul(fv_set(2.0f), d[ZZ]), fv_mul(fv_set(3.0f), d[XX])), fv_mul(fv_set(3.0f), d[YY]))));
    case 12: return fv_mul(fv_set(SH_C3[4]), fv_mul(d[X], fv_sub(fv_sub(fv_mul(fv_set(4.0f), d[ZZ]), d[XX]), d[YY])));
    case 13: return fv_mul(fv_set(SH_C3[5]), fv_mul(d[Z], fv_sub(d[XX], d[YY])));
    default: return fv_mul(fv_set(SH_C3[6]), fv_mul(d[X], fv_sub(d[XX], fv_mul(fv_set(3.0f), d[YY]))));
  }
}
static inline void rest_gradient(int k, const rows_t *rows, int B, f32 (*g)[LANES]) {
  fv sum[3] = {Q6_V_vzero(), Q6_V_vzero(), Q6_V_vzero()};
  for (int v = 0; v < B; v++) {
    const fv b = basis_rows(k, &rows[v]);
    const HVX_VectorPred on = Q6_Q_vand_VR(*(const fv *)rows[v].on, -1);
    for (int c = 0; c < 3; c++) sum[c] = Q6_V_vmux_QVV(on, Q6_Vsf_vadd_VsfVsf(sum[c], fv_mul(b, *(const fv *)rows[v].g[c])), sum[c]);
  }
  for (int c = 0; c < 3; c++) *(fv *)g[c] = sum[c];
}
#else
static inline void rest_gradient(int k, const rows_t *rows, int B, f32 (*g)[LANES]) {
  for (int l = 0; l < LANES; l++) {
    v3 sum = {0.f, 0.f, 0.f};
    for (int v = 0; v < B; v++) {
      if (!rows[v].on[l]) continue;
      const f32 *const d = &rows[v].d[0][l];
      const dir_t dl = {d[0], d[LANES], d[2 * LANES], d[3 * LANES], d[4 * LANES], d[5 * LANES], d[6 * LANES], d[7 * LANES], d[8 * LANES]};
      sum = v3_add(sum, scale_v3(basis(k, &dl), (v3){rows[v].g[0][l], rows[v].g[1][l], rows[v].g[2][l]}));
    }
    g[0][l] = sum.x; g[1][l] = sum.y; g[2][l] = sum.z;
  }
}
#endif

// ---- a warp: the Gaussians idx0 to idx0 + 31
static void warp(const step_t *s, const int idx0, const u32 step_hash) {
  const int P = s->P, B = s->B, words = (P + 31) >> 5;
  if (idx0 >= P) return;   // no Gaussian: no thread of the warp takes a step or reads anything
  u32 vv[LANES], update_mask = 0;
  v3 mean[LANES], mean_gradient[LANES];
  f32 only_gradient[LANES], scale_grad[LANES * 3], rotation_grad[LANES * 4];
  u32 only_applies = 0;
  // computeCov2DAndStep
  for (int l = 0; l < LANES; l++) {
    const int idx = idx0 + l;
    const bool valid = idx < P;
    u32 views = 0;
    if (valid)
      for (int v = 0; v < B; v++) views |= (s->vis[(i64)v * words + (idx >> 5)] >> (idx & 31) & 1u) << v;
    vv[l] = views;
    const bool visible_any = views != 0u;
    v3 scale_raw = {0.0f, 0.0f, 0.0f};
    v4 rotation_raw = {0.0f, 0.0f, 0.0f, 0.0f};
    mean[l] = (v3){0.0f, 0.0f, 0.0f};
    if (visible_any) {
      scale_raw = (v3){s->scales[3 * (i64)idx], s->scales[3 * (i64)idx + 1], s->scales[3 * (i64)idx + 2]};
      rotation_raw = (v4){s->rotations[4 * (i64)idx], s->rotations[4 * (i64)idx + 1], s->rotations[4 * (i64)idx + 2], s->rotations[4 * (i64)idx + 3]};
      mean[l] = (v3){s->means[3 * (i64)idx], s->means[3 * (i64)idx + 1], s->means[3 * (i64)idx + 2]};
    }
    bool skip = false;
    if (visible_any && s->sparse != 0) {   // renderGradientIsZero
      skip = s->grads[(i64)B * P * 10 + idx] == 0.f;
      for (int v = 0; v < B && skip; v++) {
        if (!(views >> v & 1u)) continue;
        const u32 *const r = (const u32 *)(s->grads + 8 * ((i64)v * P + idx));
        if (((r[0] | r[1] | r[2] | r[3] | r[4] | r[5] | r[6] | r[7]) & 0x7fffffffu) != 0u) skip = false;
      }
    }
    m3 R = {{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}}};
    v3 act_scale = {0.0f, 0.0f, 0.0f};
    v4 act_rotation = {0.0f, 0.0f, 0.0f, 0.0f};
    f32 inv_norm = 0.0f;
    bool clamped = false;
    if (visible_any && !skip) {   // activateGaussian
      const f32 norm_squared = rotation_raw.x * rotation_raw.x + rotation_raw.y * rotation_raw.y + rotation_raw.z * rotation_raw.z + rotation_raw.w * rotation_raw.w;
      inv_norm = rsqrt(__builtin_fmaxf(norm_squared, 1.0e-24f));
      act_scale = (v3){exp_approx(scale_raw.x), exp_approx(scale_raw.y), exp_approx(scale_raw.z)};
      act_rotation = (v4){rotation_raw.x * inv_norm, rotation_raw.y * inv_norm, rotation_raw.z * inv_norm, rotation_raw.w * inv_norm};
      clamped = norm_squared < 1.0e-24f;
      R = quat_to_rotation(act_rotation);
    }
    const u32 cov_views = skip ? 0u : views;
    only_gradient[l] = 0.0f;
    if (skip && s->entropy_weight != 0.0f) {
      const f32 raw = s->op_param[idx];
      bool applies;
      only_gradient[l] = opacity_entropy(s, sigmoid(raw), raw, views, &applies);
      only_applies |= (u32)applies << l;
    }
    m3 gsr = {{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}}};
    v3 mean_grad = {0.0f, 0.0f, 0.0f};
    for (int v = 0; v < B; v++) {
      if (!(cov_views >> v & 1u)) continue;
      const f32 *const record = s->grads + 8 * ((i64)v * P + idx);
      const v3 m = cov2d_backward(mean[l], act_scale, &R, s->intr + 6 * v, s->view + 16u * (u32)s->image[v], record, record[0], record[1], &gsr);
      mean_grad = v == 0 ? m : v3_add(mean_grad, m);
    }
    if (s->stats && visible_any) {   // the densification's statistics: two sums of lengths, a count, a flag
      u8 *const st = s->stats + 12 * (i64)idx;
      f32 accum = NFC_LD(f32, st), accum_abs = NFC_LD(f32, st + 4);
      u16 denom = NFC_LD(u16, st + 8);
      for (int v = 0; v < B; v++) {
        if (!(views >> v & 1u)) continue;
        const f32 *const g2 = s->grads + 8 * ((i64)v * P + idx);
        f32 ax = 0.f, ay = 0.f;
        if (s->abs_grads) { ax = s->abs_grads[2 * ((i64)v * P + idx)]; ay = s->abs_grads[2 * ((i64)v * P + idx) + 1]; }
        accum += __builtin_sqrtf(g2[0] * g2[0] + g2[1] * g2[1]);
        accum_abs += __builtin_sqrtf(ax * ax + ay * ay);
        denom++;
      }
      NFC_ST(f32, st, accum); NFC_ST(f32, st + 4, accum_abs); NFC_ST(u16, st + 8, denom);
      NFC_ST(u16, st + 10, (u16)(NFC_LD(u16, st + 10) | 1u));
    }
    mean_gradient[l] = visible_any && !skip ? mean_grad : (v3){0.0f, 0.0f, 0.0f};
    const bool update = valid && (s->sparse == 0 || visible_any) && !skip;
    v3 grad_scale = {0.f, 0.f, 0.f};
    v4 grad_rotation = {0.f, 0.f, 0.f, 0.f};
    if (update && visible_any) {   // scaleRotationGrad
      const m3 dL_dRt = {{v3_scale((v3){gsr.c[0].x, gsr.c[1].x, gsr.c[2].x}, act_scale.x), v3_scale((v3){gsr.c[0].y, gsr.c[1].y, gsr.c[2].y}, act_scale.y),
                          v3_scale((v3){gsr.c[0].z, gsr.c[1].z, gsr.c[2].z}, act_scale.z)}};
      grad_scale = (v3){dot3((v3){R.c[0].x, R.c[1].x, R.c[2].x}, dL_dRt.c[0]), dot3((v3){R.c[0].y, R.c[1].y, R.c[2].y}, dL_dRt.c[1]),
                        dot3((v3){R.c[0].z, R.c[1].z, R.c[2].z}, dL_dRt.c[2])};
      const v4 g = quat_to_rotation_backward(act_rotation, &dL_dRt), q = act_rotation;
      const f32 g_dot_q = clamped ? 0.0f : (g.x * q.x + g.y * q.y) + (g.z * q.z + g.w * q.w);
      grad_rotation = (v4){(g.x - q.x * g_dot_q) * inv_norm, (g.y - q.y * g_dot_q) * inv_norm, (g.z - q.z * g_dot_q) * inv_norm, (g.w - q.w * g_dot_q) * inv_norm};
    }
    scale_grad[3 * l] = grad_scale.x; scale_grad[3 * l + 1] = grad_scale.y; scale_grad[3 * l + 2] = grad_scale.z;
    rotation_grad[4 * l] = grad_rotation.x; rotation_grad[4 * l + 1] = grad_rotation.y; rotation_grad[4 * l + 2] = grad_rotation.z; rotation_grad[4 * l + 3] = grad_rotation.w;
    update_mask |= (u32)update << l;
  }
  main_adam(s, s->sc_param, s->sc_mom, s->sc_exp, idx0, 3, scale_grad, update_mask, s->scale_step, STREAM_SCALE, 0, s->ema_scaling, true, step_hash);
  main_adam(s, s->rot_param, s->rot_mom, s->rot_exp, idx0, 4, rotation_grad, update_mask, s->rotation_step, STREAM_ROTATION, 0, 0, false, step_hash);

  // computeColorFromSHAndStep
  const int degree = s->degree, coefficients = degree > 0 ? (degree + 1) * (degree + 1) - 1 : 0;
  const i8 *const rest = s->sh_rest + (i64)idx0 * SH_ROWS;   // the block's rows of the colours' coefficients, as the kernel reads them
  const u32 *const rest_exponents = (const u32 *)(rest + SH_VALUES * LANES);
  u32 color_views[LANES], active_mask = 0;
  v3 direction[LANES][VIEWS], gradient[LANES][VIEWS];
  f32 xyz_grad[LANES * 3], dc_grad[3][LANES];
  for (int l = 0; l < LANES; l++) {
    const int idx = idx0 + l;
    const u32 views = vv[l];
    const bool visible_any = views != 0u, update_self = update_mask >> l & 1u;
    const u32 cv = update_self ? views : 0u;
    color_views[l] = cv;
    active_mask |= (u32)(cv != 0u) << l;
    v3 xyz_accum = {0.f, 0.f, 0.f};
    if (visible_any) xyz_accum = mean_gradient[l];
    v3 dc_gradient = {0.f, 0.f, 0.f};
    for (int v = 0; v < B; v++) {
      direction[l][v] = gradient[l][v] = (v3){0.f, 0.f, 0.f};
      if (!(cv >> v & 1u)) continue;
      // colorGradient
      const f32 *const record = s->grads + 8 * ((i64)v * P + idx);
      const u32 *const clamp_word = s->clamped + (i64)v * words + (idx >> 5);
      const u32 bit = 1u << (idx & 31), plane = (u32)B * (u32)words;
      v3 dL_dRGB = {record[5], record[6], record[7]};
      dL_dRGB.x *= (f32)(clamp_word[0] & bit ? 0 : 1);
      dL_dRGB.y *= (f32)(clamp_word[plane] & bit ? 0 : 1);
      dL_dRGB.z *= (f32)(clamp_word[2 * plane] & bit ? 0 : 1);
      v3 direction_v = {0.f, 0.f, 0.f};
      if (degree > 0) {   // computeColorFromSHPositionGradient
        const f32 *const cam = s->campos + 3 * (i64)s->image[v];
        const v3 d = v3_sub(mean[l], (v3){cam[0], cam[1], cam[2]});
        const f32 inv_dir_len = rsqrt(fma_rn(d.z, d.z, fma_rn(d.y, d.y, d.x * d.x)));
        const v3 dir = v3_scale(d, inv_dir_len);
        const dir_t sd = dir_of(dir);
        v3 dL_ddir = {0.0f, 0.0f, 0.0f};
        direction_v = dir;
        for (int k = 0; k < coefficients; k++) {
          const u32 word = rest_exponents[k];
          const i8 *const row = rest + 3 * k * LANES;
          const u16 red_green = ((const u16 *)row)[l];
          const v3 coefficient = {(f32)(i8)(u8)red_green * sh_rest_scale(word, 0), (f32)(i8)(u8)(red_green >> 8) * sh_rest_scale(word, 1),
                                  (f32)row[2 * LANES + l] * sh_rest_scale(word, 2)};
          dL_ddir = v3_add(dL_ddir, v3_scale(basis_gradient(k, &sd), dot3(coefficient, dL_dRGB)));
        }
        const v3 tangent = v3_sub(dL_ddir, scale_v3(dot3(dir, dL_ddir), dir));   // dnormvdv
        xyz_accum = v3_add(xyz_accum, scale_v3(inv_dir_len, tangent));
      }
      direction[l][v] = direction_v;
      gradient[l][v] = dL_dRGB;
    }
    for (int v = 0; v < B; v++) {
      if (!(cv >> v & 1u)) continue;
      const v3 g = scale_v3(SH_C0, gradient[l][v]);
      dc_gradient = B == 1 ? g : v3_add(dc_gradient, g);
    }
    xyz_grad[3 * l] = xyz_accum.x; xyz_grad[3 * l + 1] = xyz_accum.y; xyz_grad[3 * l + 2] = xyz_accum.z;
    dc_grad[0][l] = dc_gradient.x; dc_grad[1][l] = dc_gradient.y; dc_grad[2][l] = dc_gradient.z;
  }
  const u32 live_mask = P - idx0 >= LANES ? 0xffffffffu : (1u << (P - idx0)) - 1u;
  if (update_mask) {   // dcAdamStepGaussian
    u32 *const state = s->dc_state + (i64)idx0 * STATE_ROWS, *const exponent_address = (u32 *)(s->dc_exp + (i64)idx0 * 2);
    const u32 exponents = *exponent_address;
    u32 old[LANES];
    f32 delta[LANES][3];
    for (int l = 0; l < LANES; l++) old[l] = live_mask >> l & 1u ? state[l] : 0u;
    const u32 next = shared_step(s->dc_param + (i64)idx0 * 3, state, old, exponents, dc_grad, live_mask, update_mask, s->beta1, s->beta2,
                                 (1.0f - s->beta2) * (1.0f / 3.0f), s->eps, s->dc_step, s->ibc2, step_hash, idx0, STREAM_DC, delta);
    if (next != exponents) *exponent_address = next;
  }
  main_adam(s, s->xyz_param, s->xyz_mom, s->xyz_exp, idx0, 3, xyz_grad, update_mask, s->xyz_step, STREAM_XYZ, 0, 0, false, step_hash);
  {   // the opacity
    f32 opacity_gradient[LANES], entropy[LANES];
    u32 opacity_mask = update_mask | only_applies;
    for (int l = 0; l < LANES; l++) {
      const int idx = idx0 + l;
      opacity_gradient[l] = 0.0f;
      entropy[l] = only_applies >> l & 1u ? only_gradient[l] : 0.0f;
      if (update_mask >> l & 1u) {
        const f32 raw = s->op_param[idx], sig = sigmoid(raw), accumulated = vv[l] ? s->dopacity[idx] : 0.0f;
        opacity_gradient[l] = accumulated * (1.0f - sig) * sig;
        if (s->entropy_weight != 0.0f) { bool applies; entropy[l] = opacity_entropy(s, sig, raw, vv[l], &applies); }
      }
    }
    main_adam(s, s->op_param, s->op_mom, s->op_exp, idx0, 1, opacity_gradient, opacity_mask, s->opacity_step, STREAM_OPACITY, entropy, s->ema_opacity,
              false, step_hash);
  }
  // shAdamStepGaussian
  if (!active_mask || degree <= 0) return;
  const u32 sh_live = s->sh_count - idx0 >= LANES ? 0xffffffffu : s->sh_count > idx0 ? (1u << (s->sh_count - idx0)) - 1u : 0u;
  i8 *const values = s->sh_param + (i64)idx0 * SH_ROWS;
  u32 *const state = s->sh_state + (i64)idx0 * STATE_ROWS;
  u32 *const moment_exponents = (u32 *)(s->sh_exp + (i64)idx0 * 2) + 1, *const param_exponents = (u32 *)(values + SH_VALUES * LANES);
  u32 moment_words[LANES], param_words[LANES], next_moment_words[LANES], next_param_words[LANES];
  for (int l = 0; l < LANES; l++) {
    moment_words[l] = next_moment_words[l] = l < coefficients ? moment_exponents[l] : 0u;
    param_words[l] = next_param_words[l] = l < coefficients ? param_exponents[l] : 0u;
  }
  // a view's directions, colour gradients and the Gaussians that take the step for it, a row of 32 for each value
  rows_t rows[VIEWS];
  for (int v = 0; v < B; v++)
    for (int l = 0; l < LANES; l++) {
      const dir_t d = dir_of(direction[l][v]);
      const f32 dv[9] = {d.x, d.y, d.z, d.xx, d.yy, d.zz, d.xy, d.yz, d.xz};
      for (int i = 0; i < 9; i++) rows[v].d[i][l] = dv[i];
      rows[v].g[0][l] = gradient[l][v].x; rows[v].g[1][l] = gradient[l][v].y; rows[v].g[2][l] = gradient[l][v].z;
      rows[v].on[l] = color_views[l] >> v & 1u ? 0xffffffffu : 0u;
    }
  const f32 moment2_weight = (1.0f - s->sh_beta2) * (1.0f / 3.0f);
  for (int k = 0; k < coefficients; k++) {
    i8 *const row = values + 3 * k * LANES;
    u32 *const words_k = state + (k + 1) * LANES;
    u32 old[LANES];
    u16 old_red_green[LANES];
    i8 old_blue[LANES];
    f32 g[3][LANES] ROW_ALIGN, delta[LANES][3];
    for (int l = 0; l < LANES; l++) {
      const bool live = sh_live >> l & 1u;
      old[l] = live ? words_k[l] : 0u;
      old_red_green[l] = live ? ((const u16 *)row)[l] : 0u;
      old_blue[l] = live ? row[2 * LANES + l] : 0;
    }
    rest_gradient(k, rows, B, g);
    // shAdamStepCoefficient
    const u32 next_exponents = shared_step(0, words_k, old, moment_words[k], g, sh_live, active_mask, s->sh_beta1, s->sh_beta2, moment2_weight,
                                           s->sh_eps, s->sh_step, s->ibc2, step_hash, idx0, STREAM_SH_ROOT + (u32)k * 3u, delta);
    const u32 pe = param_words[k];
    f32 x[LANES][3];
    i8 next_values[LANES][3];
    u32 next_param_exponents = 0;
    for (int c = 0; c < 3; c++) {   // quantizeShCoefficient
      const f32 scale = sh_rest_scale(pe, c);
      u32 bits = 0;
      for (int l = 0; l < LANES; l++) {
        const i8 old_value = c == 2 ? old_blue[l] : (i8)(u8)(old_red_green[l] >> (8 * c));
        x[l][c] = (f32)old_value * scale - delta[l][c];
        if ((sh_live >> l & 1u) && abs_bits(x[l][c]) > bits) bits = abs_bits(x[l][c]);
      }
      const int exponent = sh_rest_exponent(bits);
      const f32 down = pow2(-exponent);
      for (int l = 0; l < LANES; l++)
        next_values[l][c] = (i8)nfc_f2i32((f64)nfc_floorf(0, nfc_ffma_rm(0, x[l][c], down, uniform(step_hash, STREAM_SH_REST + (u32)k * 3u + (u32)c, (u32)(idx0 + l)))));
      next_param_exponents |= (u32)(exponent & 0xff) << (8 * c);
    }
    for (int l = 0; l < LANES; l++) {
      if (!(sh_live >> l & 1u)) continue;
      const u16 next_red_green = (u16)((u8)next_values[l][0] | (u16)(u8)next_values[l][1] << 8);
      if (next_red_green != old_red_green[l]) ((u16 *)row)[l] = next_red_green;
      if (next_values[l][2] != old_blue[l]) row[2 * LANES + l] = next_values[l][2];
    }
    next_moment_words[k] = next_exponents;
    next_param_words[k] = next_param_exponents;
  }
  for (int l = 0; l < coefficients; l++) {
    if (next_moment_words[l] != moment_words[l]) moment_exponents[l] = next_moment_words[l];
    if (next_param_words[l] != param_words[l]) param_exponents[l] = next_param_words[l];
  }
}

// preprocessAndStepCUDA<B>(P, degree, means, visibility_filter_bits, scales, rotations, intrinsics, viewmatrix, sh_rest, clamped_bits,
// campos, dL_dmean2D_conic_color, dL_dmean2D_abs, dL_dopacity, image_indices, sh_adam, step)
static int step_block(const nfc_launch *l, const u32 *block3, const int B) {
  const u32 *const p = l->k->params;
  if (l->k->nparams != 17 || l->block[0] != THREADS || l->block[1] != 1 || l->block[2] != 1 || l->grid[1] != 1 || l->grid[2] != 1) return 0;
  if (p[2 * 6 + 1] != 24u * (u32)B || p[2 * 14 + 1] != 16 || p[2 * 15 + 1] != 40 || p[2 * 16 + 1] != 232) return 0;   // the structs' sizes
  // pair_overflow::overflowed(): the module's pointer to the flag of too many pairs, where a step is not taken
  const u8 *const flag_at = nfc_launch_var(l, "pair_overflow15c_overflow_flagE", 8);
  if (!flag_at) return 0;
  const u32 *const flag = (const u32 *)NFC_LDP(flag_at);
  if (flag && *flag != 0u) return 1;
  const u8 *const sh = NFC_ARG(l, 15), *const st = NFC_ARG(l, 16);
#define PTR(T, at) ((T *)NFC_LDP(at))
  const step_t s = {
      .P = NFC_LD(i32, NFC_ARG(l, 0)), .degree = NFC_LD(i32, NFC_ARG(l, 1)), .B = B,
      .means = PTR(const f32, NFC_ARG(l, 2)), .vis = PTR(const u32, NFC_ARG(l, 3)), .scales = PTR(const f32, NFC_ARG(l, 4)),
      .rotations = PTR(const f32, NFC_ARG(l, 5)), .intr = (const f32 *)NFC_ARG(l, 6), .view = PTR(const f32, NFC_ARG(l, 7)),
      .sh_rest = PTR(const i8, NFC_ARG(l, 8)), .clamped = PTR(const u32, NFC_ARG(l, 9)), .campos = PTR(const f32, NFC_ARG(l, 10)),
      .grads = PTR(const f32, NFC_ARG(l, 11)), .abs_grads = PTR(const f32, NFC_ARG(l, 12)), .dopacity = PTR(const f32, NFC_ARG(l, 13)),
      .image = {NFC_LD(i32, NFC_ARG(l, 14)), NFC_LD(i32, NFC_ARG(l, 14) + 4), NFC_LD(i32, NFC_ARG(l, 14) + 8), NFC_LD(i32, NFC_ARG(l, 14) + 12)},
      .sh_param = PTR(i8, sh), .sh_state = PTR(u32, sh + 8), .sh_exp = PTR(i8, sh + 16), .sh_count = NFC_LD(i32, sh + 24),
      .sh_beta1 = NFC_LD(f32, sh + 28), .sh_beta2 = NFC_LD(f32, sh + 32), .sh_eps = NFC_LD(f32, sh + 36),
      .xyz_param = PTR(f32, st), .xyz_mom = PTR(u16, st + 8), .xyz_exp = PTR(i8, st + 16), .dc_param = PTR(f32, st + 24),
      .dc_state = PTR(u32, st + 32), .dc_exp = PTR(i8, st + 40), .op_param = PTR(f32, st + 48), .op_mom = PTR(u16, st + 56),
      .op_exp = PTR(i8, st + 64), .sc_param = PTR(f32, st + 72), .sc_mom = PTR(u16, st + 80), .sc_exp = PTR(i8, st + 88),
      .rot_param = PTR(f32, st + 96), .rot_mom = PTR(u16, st + 104), .rot_exp = PTR(i8, st + 112), .sparse = NFC_LD(i32, st + 120),
      .opacity_raw_lr = NFC_LD(f32, st + 124), .entropy_rcp = PTR(const f32, st + 128), .stats = PTR(u8, st + 136),
      .entropy_weight = NFC_LD(f32, st + 144), .cutoff = NFC_LD(f32, st + 148), .limit = NFC_LD(f32, st + 152), .xyz_step = NFC_LD(f32, st + 156),
      .dc_step = NFC_LD(f32, st + 160), .opacity_step = NFC_LD(f32, st + 164), .reg_lr = NFC_LD(f32, st + 168), .reg_coef = NFC_LD(f32, st + 172),
      .scale_step = NFC_LD(f32, st + 176), .rotation_step = NFC_LD(f32, st + 180), .beta1 = NFC_LD(f32, st + 184), .beta2 = NFC_LD(f32, st + 188),
      .eps = NFC_LD(f32, st + 192), .ibc2 = NFC_LD(f32, st + 196), .adam_step = NFC_LD(u32, st + 200), .sh_step = NFC_LD(f32, st + 204),
      .ema_opacity = PTR(u16, st + 208), .ema_scaling = PTR(u16, st + 216), .ema_weight = NFC_LD(f32, st + 224)};
#undef PTR
  if (s.P < 0 || s.degree > 3) return 0;
  const u32 step_hash = pcg_hash(s.adam_step);
  // descendingBlockThreadRank: the last block has the first Gaussians
  const i64 first = (i64)(l->grid[0] - 1u - block3[0]) * THREADS;
  for (int w = 0; w < THREADS / LANES; w++)
    if (first + w * LANES < s.P) warp(&s, (int)(first + w * LANES), step_hash);
  return 1;
}
static int step_1(const nfc_launch *l, const u32 *b) { return step_block(l, b, 1); }
static int step_2(const nfc_launch *l, const u32 *b) { return step_block(l, b, 2); }
static int step_3(const nfc_launch *l, const u32 *b) { return step_block(l, b, 3); }
static int step_4(const nfc_launch *l, const u32 *b) { return step_block(l, b, 4); }

NFC_NATIVES({"__nfcxx_k_preprocessAndStepCUDA_1", step_1, 0, begin}, {"__nfcxx_k_preprocessAndStepCUDA_2", step_2, 0, begin},
            {"__nfcxx_k_preprocessAndStepCUDA_3", step_3, 0, begin}, {"__nfcxx_k_preprocessAndStepCUDA_4", step_4, 0, begin});
