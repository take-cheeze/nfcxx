// InstantGS's preprocessCUDA (rasterizer/forward.cu with rasterizer/tile_walk.cuh) written by hand for a processor
// (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md). A thread projects a Gaussian for a view: its centre, its conic, its opacity and its
// colour, and the count of the tiles its ellipse touches; with EMIT it also writes a key for each of those tiles, at a place that
// the block's threads share out with sums over the warps. Most Gaussians of a view are off the image and done after a few
// operations, but each thread still votes and shuffles a dozen times with its warp. Here a block is three loops over its 64
// threads: project, the words of the votes, the keys.
//
// Each step and each float operation is the kernel's, in its order, so the results are the compiled kernel's where a product and
// a sum are not fused (NFCXX_CUDA_FMAD=0 for both).
#include "nfcxx_kernel.h"

enum { THREADS = 64, LANES = 32, SH_VALUES = 45, SH_ROWS = 47, LARGE_SPLAT_TILES = 64, MAX_COUNTED_SLICES = 16, EMIT_PAIRS = 0,
       EMIT_COUNTED_LARGE = 1, EMIT_UNCOUNTED_LARGE = 2, DEPTH_BUDGET = 32 };

typedef struct { f32 x, y; } f2;
typedef struct { f32 x, y, z; } v3;
typedef struct { f32 x, y, z, w; } f4;
typedef struct { i32 x, y; } i2;
typedef struct { v3 c[3]; } m3;   // by column, then row

// PreprocessArgs as the host passes it: pointers are 8 bytes here too, and a float2 is aligned as CUDA's (8 bytes)
typedef struct { f32 x, y; } __attribute__((aligned(8))) af2;
typedef struct {
  i32 B, P, D;
  u64 orig_points, scales, rotations, opacities, dc, sh_rest, clamped_bits, viewmatrix, cam_pos;
  f32 compact_box_mult;
  af2 image_centre, last_pixel;
  af2 grid_max, slack_max;   // OffGridBounds
  f32 tmax_rotation, tmax_covariance;
  f32 intrinsics[8][6];     // limx, limy, focal_x, focal_y, inv_tan_fovx, inv_tan_fovy
  i32 image_indices[8];
  u64 means2D_conic_opacity, rgb_opacity;
  u32 grid[3];
  u64 tiles_touched, cov2D_depth, visibility_filter_bits, point_list_keys_ids_unsorted, emit_counter;
  u32 emit_cap;
  f32 depth_scale;
  i32 packed_begin_bit;
  u64 large_splat_list;
  u32 counted_large_cap;
  u32 views_d, views_reciprocal;
} args_t;

typedef struct {
  const args_t *a;
  const f32 *points, *scales, *rotations, *opacities, *dc, *view, *cam_pos;
  const i8 *sh_rest;
  u32 *clamped, *tiles_touched, *vis, *counter, *m2co, *rgb, *large;
  f32 *cov2D_depth;
  u64 *keys;
  bool emit, batch;
} ctx_t;

typedef struct {
  bool valid, along_y;
  f32 disc, t, inv_a_v;
  f2 lo, hi;
  f32 u_at_v_lo, u_at_v_hi;
  i2 rect_lo, rect_hi, cut_lo, cut_hi;
} geom_t;
typedef struct { u64 *keys; u32 off, idx, tile_base, max_emit; f32 depth, depth_scale; int begin_bit, end_bit; } emit_t;

#define LOG2E 1.4426950408889634f
static inline f32 rcp(f32 x) { return 1.0f / x; }
static inline f32 rsqrt(f32 x) { return 1.0f / __builtin_sqrtf(x); }
static inline f32 exp_approx(f32 x) { return __builtin_exp2f(x * LOG2E); }
static inline f32 sigmoid(f32 x) { return rcp(1.0f + exp_approx(-x)); }
static inline int to_int(f32 x) { return nfc_f2i32((f64)x); }
static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline bool is_finite(f32 x) { return (nfc_u32_of(x) & 0x7f800000u) != 0x7f800000u; }
static inline f32 pow2(int e) { return nfc_f32_of((u32)((127 + e) << 23)); }
static inline v3 v3_add(v3 a, v3 b) { return (v3){a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline v3 v3_mul(v3 a, v3 b) { return (v3){a.x * b.x, a.y * b.y, a.z * b.z}; }
static inline v3 v3_scale(v3 v, f32 s) { return (v3){v.x * s, v.y * s, v.z * s}; }   // vec3 * float
static inline v3 scale_v3(f32 s, v3 v) { return (v3){s * v.x, s * v.y, s * v.z}; }   // float * vec3
static inline f32 dot3(v3 a, v3 b) { const v3 p = v3_mul(a, b); return p.x + p.y + p.z; }

// ---- the tiles of an ellipse (rasterizer/tile_walk.cuh)
static inline f2 ellipse_intersection(f4 con_o, f32 disc, f32 t, f2 p, bool along_y, f32 u_line, f32 inv_a_v) {
  const f32 h = u_line - (along_y ? p.y : p.x), a_v = along_y ? con_o.x : con_o.z;
  const f32 root = __builtin_sqrtf(__builtin_fmaxf(0.0f, disc * h * h + t * a_v));
  const f32 p_v = along_y ? p.x : p.y;
  return (f2){(-con_o.y * h - root) * inv_a_v + p_v, (-con_o.y * h + root) * inv_a_v + p_v};
}
static inline u64 pack_payload(u64 key, u32 value, int begin_bit, int end_bit) {
  const u64 low_mask = ((u64)1 << begin_bit) - 1u, payload = value, sorted_mask = (((u64)1 << end_bit) - 1u) & ~low_mask;
  return (key & sorted_mask) | (payload & low_mask) | ((payload >> begin_bit) << end_bit);
}
static inline u32 sort_depth(f32 depth, int begin_bit, f32 depth_scale) {   // encodePackedSortDepth
  const int depth_bits = DEPTH_BUDGET - begin_bit;
  const u32 max_depth_key = ((u32)1 << depth_bits) - 1u;
  const f32 q = depth / (depth + depth_scale);
  const u32 k = nfc_rmi_u32(0, q * (f32)((u32)1 << depth_bits));
  return (k < max_depth_key ? k : max_depth_key) << begin_bit;
}
static inline u64 sentinel_key(int begin_bit, int end_bit) {
  return pack_payload(((u64)0xFFFFFFFFu) << DEPTH_BUDGET | 0x7f7fffffu, 0xFFFFFFFFu, begin_bit, end_bit);
}
static inline void pad_sentinels(u64 *keys, u32 base, u32 from, u32 to, int begin_bit, int end_bit) {
  const u64 sentinel = sentinel_key(begin_bit, end_bit);
  for (u32 f = from; f < to; f++) keys[base + f] = sentinel;
}
static inline i2 slice_tiles(const geom_t *g, f32 u0, f32 u1, f2 lower, f2 upper, f32 inv_tile_v, i2 rect_lo, i2 rect_hi) {
  const bool holds_v_lo = u0 <= g->u_at_v_lo && g->u_at_v_lo < u1, holds_v_hi = u0 <= g->u_at_v_hi && g->u_at_v_hi < u1;
  const f32 v_lo = holds_v_lo ? g->lo.y : __builtin_fminf(lower.x, upper.x), v_hi = holds_v_hi ? g->hi.y : __builtin_fmaxf(lower.y, upper.y);
  return (i2){imax(rect_lo.y, imin(rect_hi.y, to_int(v_lo * inv_tile_v))), imin(rect_hi.y, imax(rect_lo.y, to_int(v_hi * inv_tile_v + 1)))};
}
enum { COUNT, TEST_RECTANGLE, EMIT };
static inline u32 process_tiles(const int purpose, const geom_t *g, f4 con_o, f2 p, const u32 *grid, const emit_t *emit) {
  const i2 rect_lo = purpose == TEST_RECTANGLE ? g->rect_lo : g->cut_lo, rect_hi = purpose == TEST_RECTANGLE ? g->rect_hi : g->cut_hi;
  const f32 tile_u = g->along_y ? 8 : 16, inv_tile_v = g->along_y ? 1.0f / 16 : 1.0f / 8;
  u64 key_without_tile = 0u;
  u32 touched = 0, off = 0;
  if (purpose == EMIT) {
    key_without_tile = pack_payload(sort_depth(emit->depth, emit->begin_bit, emit->depth_scale), emit->idx, emit->begin_bit, emit->end_bit);
    off = emit->off;
  }
  const f2 empty_span = {g->hi.y, g->lo.y};
  f32 u0 = rect_lo.x * tile_u;
  f2 lower = g->lo.x <= u0 ? ellipse_intersection(con_o, g->disc, g->t, p, g->along_y, u0, g->inv_a_v) : empty_span;   // firstSpan
  f2 upper = empty_span;
  for (int u = rect_lo.x; u < rect_hi.x; u++) {
    const f32 u1 = u0 + tile_u;
    if (u1 <= g->hi.x) upper = ellipse_intersection(con_o, g->disc, g->t, p, g->along_y, u1, g->inv_a_v);
    const i2 tiles = slice_tiles(g, u0, u1, lower, upper, inv_tile_v, rect_lo, rect_hi);
    if (purpose == EMIT) {
      for (int v = tiles.x; v < tiles.y; v++)
        if (++touched <= emit->max_emit) {
          const u32 tile = g->along_y ? (u32)u * grid[0] + (u32)v : (u32)v * grid[0] + (u32)u;
          emit->keys[off++] = key_without_tile | (u64)(emit->tile_base + tile) << DEPTH_BUDGET;
        }
    } else {
      touched += (u32)imax(0, tiles.y - tiles.x);
    }
    if (purpose == TEST_RECTANGLE && touched != 0) break;
    lower = upper;
    u0 = u1;
  }
  return touched;
}
static inline geom_t prepare_tile_walk(f2 p, f4 con_o, const u32 *grid, f32 compact_box_mult, f2 last_pixel) {
  geom_t g;
  __builtin_memset(&g, 0, sizeof g);
  const f32 disc = con_o.y * con_o.y - con_o.x * con_o.z;
  const f32 t_full = __builtin_log2f(con_o.w * 256);
  const f32 t = compact_box_mult * t_full;
  if (!(con_o.x > 0.0f && disc < 0.0f && is_finite(disc) && t >= 0.0f && is_finite(t))) return g;
  const f32 inv_neg_disc = rcp(-disc);
  const f32 scale = t * inv_neg_disc;
  const f2 radius = {__builtin_sqrtf(scale * con_o.z), __builtin_sqrtf(scale * con_o.x)};
  const f2 lo = {p.x - radius.x, p.y - radius.y}, hi = {p.x + radius.x, p.y + radius.y};
  const i2 rect_lo = {imax(0, imin((int)grid[0], to_int(lo.x / 16))), imax(0, imin((int)grid[1], to_int(lo.y / 8)))};
  const i2 rect_hi = {imax(0, imin((int)grid[0], to_int(hi.x / 16 + 1))), imax(0, imin((int)grid[1], to_int(hi.y / 8 + 1)))};
  const int tiles_x = rect_hi.x - rect_lo.x, tiles_y = rect_hi.y - rect_lo.y;
  if (tiles_x * tiles_y == 0) return g;
  const f32 cut_t = t_full + 0.0625f + (1.0f / 262144.0f) * (8.0f * con_o.x * con_o.z * inv_neg_disc * t_full + 256.0f * con_o.x + 64.0f * con_o.z);
  const f32 half_x = __builtin_sqrtf(cut_t * con_o.z * inv_neg_disc), half_y = __builtin_sqrtf(cut_t * con_o.x * inv_neg_disc);
  const i2 pix_min = {to_int(__builtin_fmaxf(nfc_ceilf(0, p.x - half_x), 0.0f)), to_int(__builtin_fmaxf(nfc_ceilf(0, p.y - half_y), 0.0f))};
  const i2 pix_max = {to_int(__builtin_fminf(nfc_floorf(0, p.x + half_x), last_pixel.x)), to_int(__builtin_fminf(nfc_floorf(0, p.y + half_y), last_pixel.y))};
  const i2 cut_lo = {imax(rect_lo.x, pix_min.x >> 4), imax(rect_lo.y, pix_min.y >> 3)};
  i2 cut_hi = {imin(rect_hi.x, (pix_max.x >> 4) + 1), imin(rect_hi.y, (pix_max.y >> 3) + 1)};
  if (pix_min.x > pix_max.x || pix_min.y > pix_max.y) cut_hi.x = cut_lo.x;
  const bool along_y = tiles_y < tiles_x;
#define UV(T, v) (along_y ? (T){(v).y, (v).x} : (v))
  const f32 u = along_y ? p.y : p.x, radius_v = along_y ? radius.x : radius.y;
  const f32 inv_a_u = rcp(along_y ? con_o.z : con_o.x);
  const f32 shift = con_o.y * radius_v * inv_a_u;
  g.along_y = along_y;
  g.disc = disc;
  g.t = t;
  g.inv_a_v = rcp(along_y ? con_o.x : con_o.z);
  g.lo = UV(f2, lo);
  g.hi = UV(f2, hi);
  g.u_at_v_lo = u + shift;
  g.u_at_v_hi = u - shift;
  g.rect_lo = UV(i2, rect_lo);
  g.rect_hi = UV(i2, rect_hi);
  g.cut_lo = UV(i2, cut_lo);
  g.cut_hi = UV(i2, cut_hi);
#undef UV
  g.valid = true;
  return g;
}

// ---- the colour (common/gaussian.cuh)
typedef struct { f32 x, y, z, xx, yy, zz, xy, yz, xz; } dir_t;
#define SH_C0 0.28209479177387814f
#define SH_C1 0.4886025119029199f
static const f32 SH_C2[] = {1.0925484305920792f, -1.0925484305920792f, 0.31539156525252005f, -1.0925484305920792f, 0.5462742152960396f};
static const f32 SH_C3[] = {-0.5900435899266435f, 2.890611442640554f, -0.4570457994644658f, 0.3731763325901154f, -0.4570457994644658f,
                            1.445305721320277f, -0.5900435899266435f};
static inline f32 basis(int k, const dir_t *d) {   // shRestBasis<false>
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
static inline v3 color_from_sh(const ctx_t *c, i64 idx, v3 pos, const f32 *campos, u32 *clamp_bits) {
  const f32 *const dc = c->dc + 3 * idx;
  v3 result = scale_v3(SH_C0, (v3){dc[0], dc[1], dc[2]});
  const int deg = c->a->D;
  if (deg > 0) {
    const v3 delta = {pos.x - campos[0], pos.y - campos[1], pos.z - campos[2]};
    const f32 inverse = rsqrt(__builtin_fmaf(delta.z, delta.z, __builtin_fmaf(delta.y, delta.y, delta.x * delta.x)));
    const v3 dir = v3_scale(delta, inverse);
    const dir_t d = {dir.x, dir.y, dir.z, dir.x * dir.x, dir.y * dir.y, dir.z * dir.z, dir.x * dir.y, dir.y * dir.z, dir.x * dir.z};
    const i8 *const rest = c->sh_rest + (idx & ~(i64)(LANES - 1)) * SH_ROWS;
    const u32 *const exponents = (const u32 *)(rest + SH_VALUES * LANES);
    const int lane = (int)(idx & (LANES - 1)), coefficients = (deg + 1) * (deg + 1) - 1;
    for (int k = 0; k < coefficients; k++) {
      const u32 word = exponents[k];
      const i8 *const row = rest + 3 * k * LANES;
      const u16 red_green = ((const u16 *)row)[lane];
      const v3 sh = {(f32)(i8)(u8)red_green * pow2((i8)(u8)word), (f32)(i8)(u8)(red_green >> 8) * pow2((i8)(u8)(word >> 8)),
                     (f32)row[2 * LANES + lane] * pow2((i8)(u8)(word >> 16))};
      result = v3_add(result, scale_v3(basis(k, &d), sh));
    }
  }
  result.x += 0.5f; result.y += 0.5f; result.z += 0.5f;
  *clamp_bits = (result.x < 0 ? 1u : 0u) | (result.y < 0 ? 2u : 0u) | (result.z < 0 ? 4u : 0u);
  return (v3){result.x < 0.0f ? 0.0f : result.x, result.y < 0.0f ? 0.0f : result.y, result.z < 0.0f ? 0.0f : result.z};
}

// ---- the covariance (common/gaussian.cuh, rasterizer/projection.cuh)
static inline m3 quat_to_rotation(f4 q) {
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
static inline f4 cov2d(v3 t, f32 inv_tz, const f32 *in, v3 scale, f4 rotation, const f32 *view) {   // computeCov2D
  const f32 limx = in[0], limy = in[1], focal_x = in[2], focal_y = in[3];
  const f32 rx = t.x * inv_tz, ry = t.y * inv_tz;
  const f32 cx = __builtin_fminf(limx, __builtin_fmaxf(-limx, rx)), cy = __builtin_fminf(limy, __builtin_fmaxf(-limy, ry));
  const v3 c = {cx * t.z, cy * t.z, t.z};
  const m3 R = quat_to_rotation(rotation);
  const f32 J00 = focal_x * inv_tz, J02 = -(focal_x * c.x) * (inv_tz * inv_tz), J11 = focal_y * inv_tz, J12 = -(focal_y * c.y) * (inv_tz * inv_tz);
  const v3 T0 = {view[0] * J00 + view[2] * J02, view[4] * J00 + view[6] * J02, view[8] * J00 + view[10] * J02};
  const v3 T1 = {view[1] * J11 + view[2] * J12, view[5] * J11 + view[6] * J12, view[9] * J11 + view[10] * J12};
  const v3 u0 = project_axis(scale, &R, T0), u1 = project_axis(scale, &R, T1);
  const v3 cov = {dot3(u0, u0), dot3(u0, u1), dot3(u1, u1)};
  const f32 det_cov = __builtin_fmaxf(1e-6f, cov.x * cov.z - cov.y * cov.y);
  return (f4){cov.x + 0.1f, cov.y, cov.z + 0.1f, det_cov};
}
static inline bool off_grid_any_rotation(const args_t *a, v3 p_view, f32 inv_z, f2 p, v3 s, const f32 *view, const f32 *in, bool *centre_off) {
  const f32 gx = a->grid_max.x, gy = a->grid_max.y;
  if (p.x >= -16.0f && p.x < a->slack_max.x && p.y >= -16.0f && p.y < a->slack_max.y) return false;
  if (!(a->compact_box_mult > 0.0f && __builtin_fabsf(p.x) < 16777216.0f && __builtin_fabsf(p.y) < 16777216.0f)) return false;
  *centre_off = true;
  const f32 smax = __builtin_fmaxf(s.x, __builtin_fmaxf(s.y, s.z));
  const f32 cx = __builtin_fminf(in[0], __builtin_fmaxf(-in[0], p_view.x * inv_z)), cy = __builtin_fminf(in[1], __builtin_fmaxf(-in[1], p_view.y * inv_z));
  const f32 ux0 = view[0] - cx * view[2], ux1 = view[4] - cx * view[6], ux2 = view[8] - cx * view[10];
  const f32 uy0 = view[1] - cy * view[2], uy1 = view[5] - cy * view[6], uy2 = view[9] - cy * view[10];
  const f32 jx = in[2] * inv_z, jy = in[3] * inv_z;
  const f32 smax_sq = smax * smax * 1.001f;
  const f32 bx = jx * jx * (ux0 * ux0 + ux1 * ux1 + ux2 * ux2) * smax_sq + 0.1f;
  const f32 by = jy * jy * (uy0 * uy0 + uy1 * uy1 + uy2 * uy2) * smax_sq + 0.1f;
  if (!(bx <= 1.0e4f && by <= 1.0e4f)) return false;
  const f32 ex = 2.0f * __builtin_sqrtf(a->tmax_rotation * bx) + 16.0f, ey = 2.0f * __builtin_sqrtf(a->tmax_rotation * by) + 16.0f;
  return p.x + ex < 0.0f || p.x - ex >= gx || p.y + ey < 0.0f || p.y - ey >= gy;
}
static inline bool off_grid_covariance(const args_t *a, f2 p, f4 cov, f32 det) {
  const f32 diagonal = cov.x * cov.z;
  if (!(cov.x <= 1.0e4f && cov.z <= 1.0e4f && diagonal <= 256.0f * det)) return false;
  const f32 t = a->tmax_covariance * (det / (det - diagonal * (1.0f / 500.0f)));
  const f32 ex = __builtin_sqrtf(t * cov.x) + 16.0f, ey = __builtin_sqrtf(t * cov.z) + 16.0f;
  return p.x + ex < 0.0f || p.x - ex >= a->grid_max.x || p.y + ey < 0.0f || p.y - ey >= a->grid_max.y;
}
// a Mean2DConicOpacity's conic and opacity, as negatedConicOpacity reads them from its halves
static inline f4 negated_conic(const u32 *m) {
  return (f4){-nfc_h2f(0, (u16)m[2]), -nfc_h2f(0, (u16)(m[2] >> 16)), -nfc_h2f(0, (u16)m[3]), nfc_h2f(0, (u16)(m[3] >> 16))};
}

// preprocessGaussian: whether the Gaussian is visible in the view; its clamped channels; its depth and count of tiles for the keys
static inline bool preprocess(const ctx_t *c, int cam, i64 idx, u32 *clamp_bits, f32 *pair_depth, u32 *pair_tiles) {
  const args_t *const a = c->a;
  if (idx >= a->P) return false;
  const u64 splat = c->batch ? (u64)cam * (u64)a->P + (u64)idx : (u64)idx;
  const int image_index = c->batch ? a->image_indices[cam] : 0;
  const f32 *const view = c->view + (c->batch ? image_index * 16 : 0), *const campos = c->cam_pos + (c->batch ? image_index * 3 : 0);
  const f32 *const in = a->intrinsics[cam];
  if (!c->emit) c->tiles_touched[splat] = 0;
  const f32 *const point = c->points + 3 * idx;
  const v3 p_orig = {point[0], point[1], point[2]};
  v3 p_view;
  p_view.z = (view[2] * p_orig.x + view[6] * p_orig.y + view[10] * p_orig.z) + view[14];   // inFrontOfNearPlane
  if (!(p_view.z > 0.2f)) return false;
  p_view.x = (view[0] * p_orig.x + view[4] * p_orig.y + view[8] * p_orig.z) + view[12];
  p_view.y = (view[1] * p_orig.x + view[5] * p_orig.y + view[9] * p_orig.z) + view[13];
  const f32 inv_z = rcp(p_view.z);
  const f2 point_image = {__builtin_fmaf(in[2] * p_view.x, inv_z, a->image_centre.x), __builtin_fmaf(in[3] * p_view.y, inv_z, a->image_centre.y)};
  const f32 *const sr = c->scales + 3 * idx;
  const v3 scale = {exp_approx(sr[0]), exp_approx(sr[1]), exp_approx(sr[2])};
  bool centre_off = false;
  if (off_grid_any_rotation(a, p_view, inv_z, point_image, scale, view, in, &centre_off)) return false;
  const f32 opacity_raw = c->opacities[idx];
  const f32 *const q = c->rotations + 4 * idx;
  const f32 inv_norm = rsqrt(__builtin_fmaxf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3], 1.0e-24f));
  const f4 rotation = {q[0] * inv_norm, q[1] * inv_norm, q[2] * inv_norm, q[3] * inv_norm};
  const f4 cov = cov2d(p_view, inv_z, in, scale, rotation, view);
  const f32 det = cov.x * cov.z - cov.y * cov.y;
  if (det == 0.0f) return false;
  if (centre_off && off_grid_covariance(a, point_image, cov, det)) return false;
  const f32 det_inv = rcp(det);
  const v3 conic = {cov.z * det_inv, -cov.y * det_inv, cov.x * det_inv};
  const u16 opacity_h = nfc_f2h_rn(0, sigmoid(opacity_raw) * __builtin_sqrtf(cov.w * det_inv));
  // packConicOpacity
  const f32 conic_scale = -0.5f * LOG2E;
  const u32 m[4] = {nfc_u32_of(point_image.x), nfc_u32_of(point_image.y),
                    (u32)nfc_f2h_rn(0, conic_scale * conic.x) | (u32)nfc_f2h_rn(0, conic_scale * conic.y) << 16,
                    (u32)nfc_f2h_rn(0, conic_scale * conic.z) | (u32)opacity_h << 16};
  const f4 con_o = negated_conic(m);
  const geom_t geometry = prepare_tile_walk(point_image, con_o, a->grid, a->compact_box_mult, (f2){a->last_pixel.x, a->last_pixel.y});
  if (!geometry.valid) return false;
  const bool uncounted = c->emit && geometry.rect_hi.x - geometry.rect_lo.x > MAX_COUNTED_SLICES;
  u32 *const out = c->m2co + 4 * splat;
  out[0] = m[0]; out[1] = m[1]; out[2] = m[2]; out[3] = m[3];
  const u32 tiles_count = uncounted ? 0u : process_tiles(COUNT, &geometry, con_o, point_image, a->grid, 0);
  if (tiles_count == 0u && process_tiles(TEST_RECTANGLE, &geometry, con_o, point_image, a->grid, 0) == 0u) return false;
  if (uncounted) {   // queueUncountedLargeSplat
    u32 *const list = c->large + 4 * (u64)a->counted_large_cap;
    const u32 item = __atomic_fetch_add(c->counter + EMIT_UNCOUNTED_LARGE, 1u, __ATOMIC_SEQ_CST);
    list[2 * (u64)item] = (u32)splat;
    list[2 * (u64)item + 1] = sort_depth(p_view.z, a->packed_begin_bit, a->depth_scale);
  }
  if (c->cov2D_depth) {
    f32 *const o = c->cov2D_depth + splat * 5;
    o[0] = cov.x; o[1] = cov.y; o[2] = cov.z; o[3] = p_view.z; o[4] = 0.0f;
  }
  if (!c->emit) c->tiles_touched[splat] = tiles_count;
  if (tiles_count == 0u && !uncounted) return true;
  const v3 result = color_from_sh(c, idx, p_orig, campos, clamp_bits);
  const u16 opacity_exponent = nfc_f2h_rn(0, __builtin_log2f(__builtin_fminf(nfc_h2f(0, opacity_h), 255.0f / 256.0f)));
  c->rgb[2 * splat] = (u32)nfc_f2h_rn(0, result.x) | (u32)nfc_f2h_rn(0, result.y) << 16;
  c->rgb[2 * splat + 1] = (u32)nfc_f2h_rn(0, result.z) | (u32)opacity_exponent << 16;
  if (c->emit && !uncounted) { *pair_depth = p_view.z; *pair_tiles = tiles_count; }
  return true;
}

// emitPackedPairs: the keys of a Gaussian's tiles from `off` on
static inline void emit_pairs(const ctx_t *c, f32 depth, u32 tiles_count, u32 splat, u32 off, u32 cam) {
  const args_t *const a = c->a;
  if (off >= a->emit_cap) return;
  const int end_bit = DEPTH_BUDGET + a->packed_begin_bit;
  if (tiles_count > a->emit_cap - off) { pad_sentinels(c->keys, 0u, off, a->emit_cap, a->packed_begin_bit, end_bit); return; }
  if (tiles_count > LARGE_SPLAT_TILES) {
    const u32 item = __atomic_fetch_add(c->counter + EMIT_COUNTED_LARGE, 1u, __ATOMIC_SEQ_CST);
    if (item < a->counted_large_cap) {
      u32 *const o = c->large + 4 * (u64)item;
      o[0] = splat; o[1] = off; o[2] = tiles_count; o[3] = sort_depth(depth, a->packed_begin_bit, a->depth_scale);
      return;
    }
  }
  const u32 *const m = c->m2co + 4 * (u64)splat;
  const f2 p = {nfc_f32_of(m[0]), nfc_f32_of(m[1])};
  const f4 con_o = negated_conic(m);
  const emit_t e = {c->keys, off, splat, c->batch ? cam * (a->grid[0] * a->grid[1]) : 0u, tiles_count, depth, a->depth_scale, a->packed_begin_bit, end_bit};
  const geom_t geometry = prepare_tile_walk(p, con_o, a->grid, a->compact_box_mult, (f2){a->last_pixel.x, a->last_pixel.y});   // writePairKeys
  const u32 written = geometry.valid ? process_tiles(EMIT, &geometry, con_o, p, a->grid, &e) : 0u;
  if (written != tiles_count) pad_sentinels(c->keys, off, written, tiles_count, a->packed_begin_bit, end_bit);
}

static int project_block(const nfc_launch *l, const u32 *block3, const bool emit, const bool batch) {
  if (l->k->nparams != 1 || l->k->params[1] != sizeof(args_t) || l->block[0] != THREADS || l->block[1] != 1 || l->block[2] != 1 || l->grid[1] != 1 ||
      l->grid[2] != 1)
    return 0;
  args_t a;
  __builtin_memcpy(&a, NFC_ARG(l, 0), sizeof a);
  if (a.packed_begin_bit <= 0 || a.packed_begin_bit >= 32 || a.P < 0 || a.D > 3 || a.B < 1 || a.B > 8) return 0;
#define PTR(T, x) ((T *)(uintptr_t)(x))
  const ctx_t c = {&a, PTR(const f32, a.orig_points), PTR(const f32, a.scales), PTR(const f32, a.rotations), PTR(const f32, a.opacities), PTR(const f32, a.dc),
                   PTR(const f32, a.viewmatrix), PTR(const f32, a.cam_pos), PTR(const i8, a.sh_rest), PTR(u32, a.clamped_bits), PTR(u32, a.tiles_touched),
                   PTR(u32, a.visibility_filter_bits), PTR(u32, a.emit_counter), PTR(u32, a.means2D_conic_opacity), PTR(u32, a.rgb_opacity),
                   PTR(u32, a.large_splat_list), PTR(f32, a.cov2D_depth), PTR(u64, a.point_list_keys_ids_unsorted), emit, batch};
#undef PTR
  // batchGaussianIndex: a view's blocks follow each other block by block
  u32 cam = 0;
  i64 first = (i64)block3[0] * THREADS;
  if (batch) {
    const u32 x = block3[0], qt = (u32)(((u64)x * a.views_reciprocal) >> 32), r = x - qt * a.views_d;
    cam = r >= a.views_d ? r - a.views_d : r;
    first = (i64)(i32)((qt + (r >= a.views_d)) * THREADS);
    if (cam >= 8) return 0;
  }
  bool visible[THREADS];
  u32 clamp_bits[THREADS], tiles[THREADS];
  f32 depth[THREADS];
  for (int t = 0; t < THREADS; t++) {
    clamp_bits[t] = 0u; tiles[t] = 0u; depth[t] = 0.0f;
    visible[t] = preprocess(&c, (int)cam, first + t, &clamp_bits[t], &depth[t], &tiles[t]);
  }
  if (c.vis) {   // the words of a warp's votes, which its first thread stores
    const u32 camera_words = (u32)((a.P + 31) >> 5);
    for (int w = 0; w < THREADS / LANES; w++) {
      const i64 idx = first + w * LANES;
      u32 word = 0, channel[3] = {0, 0, 0};
      for (int i = 0; i < LANES; i++) {
        word |= (u32)visible[w * LANES + i] << i;
        for (int ch = 0; ch < 3; ch++) channel[ch] |= (clamp_bits[w * LANES + i] >> ch & 1u) << i;
      }
      if (idx >= a.P) continue;
      c.vis[cam * camera_words + (u32)(idx >> 5)] = word;
      if (word != 0u)
        for (u32 ch = 0; ch < 3; ch++) c.clamped[(ch * (u32)a.B + cam) * camera_words + (u32)(idx >> 5)] = channel[ch];
    }
  }
  if (emit) {   // reserveBlockPairs: the block's keys follow each other in the order of its threads
    u32 total = 0;
    for (int t = 0; t < THREADS; t++) total += tiles[t];
    u32 off = total != 0u ? __atomic_fetch_add(c.counter + EMIT_PAIRS, total, __ATOMIC_SEQ_CST) : 0u;
    for (int t = 0; t < THREADS; t++) {
      if (tiles[t] == 0u) continue;
      const u64 splat = batch ? (u64)cam * (u64)a.P + (u64)(first + t) : (u64)(first + t);
      emit_pairs(&c, depth[t], tiles[t], (u32)splat, off, cam);
      off += tiles[t];
    }
  }
  return 1;
}
static int project_tt(const nfc_launch *l, const u32 *b) { return project_block(l, b, true, true); }
static int project_ft(const nfc_launch *l, const u32 *b) { return project_block(l, b, false, true); }
static int project_tf(const nfc_launch *l, const u32 *b) { return project_block(l, b, true, false); }
static int project_ff(const nfc_launch *l, const u32 *b) { return project_block(l, b, false, false); }

NFC_NATIVES({"__nfcxx_k_preprocessCUDA_true_true", project_tt, 0, 0}, {"__nfcxx_k_preprocessCUDA_false_true", project_ft, 0, 0},
            {"__nfcxx_k_preprocessCUDA_true_false", project_tf, 0, 0}, {"__nfcxx_k_preprocessCUDA_false_false", project_ff, 0, 0});
