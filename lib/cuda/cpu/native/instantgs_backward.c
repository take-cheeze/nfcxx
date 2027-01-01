// instantgs_backward.c: InstantGS's backward render kernel written by hand (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md).
//
// The kernel is renderCUDA<RenderVariant, CAMERA_BATCH> of instantgs/rasterizer/backward.cu (github.com/jonggul2/InstantGS at
// e2a14b9, Apache-2.0), the variant without the absolute gradients, the statistics and the background. A block is one warp. Each
// half of it takes buckets (up to 64 splats of one tile) from a queue and walks a bucket's splats from the back: a thread has a
// column of the tile's 16 x 8 pixels, in halves, and for each splat the warp sums what the pixels give to the splat's gradients
// (tensor-core products and shuffles) and adds the sums to the gradients in global memory. When the queue is empty, a half
// without work takes the lower four rows of the other half's bucket.
//
// Here the 128 pixels of a half-warp's tile are the lanes of vectors (lanes.h) and a splat is done for all of them at a time.
// The two halves go on in step as they do in the warp, every operation rounds as the kernel's does, and the sums are added in the
// kernel's order, so with one thread the gradients are the compiled kernel's bit for bit. Two things are left out, neither of
// which changes a finite gradient: the sign of a sum that is zero, and the kernel's skipping of a pair of rows in which no
// pixel of the warp takes the splat (a pixel that takes nothing has an opacity of zero here).
#include "lanes.h"
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF   // a product and a sum are fused where the kernel fuses them, by name
#endif

enum { BX = 16, BY = 8, CH = 3, MAX_SHIFT = 6, SLOTS = 1 << MAX_SHIFT };
#define CONTRIBUTOR_BITS 17
#define CONTRIBUTOR_MASK 0x1ffffu
#define DEAD_BUCKET 0xffffffffu
#define MIN_PIVOT 0x1p-24f
#define CONIC_SCALE (-0x1p-8f)
#define COLOR_SCALE 0x1p-7f
#define MEAN_UNITS 0x1.62e43p+0f

typedef struct { u32 d, reciprocal; } divisor;
static inline u32 divide(u32 x, divisor by, u32 *rem) {
  const u32 q = (u32)(((u64)x * by.reciprocal) >> 32), r = x - q * by.d;
  *rem = r >= by.d ? r - by.d : r;
  return q + (r >= by.d);
}
static inline u32 bucket_state_index(u32 i) { return (i & ~(2u * BX - 1u)) | ((i << 1) & (2u * BX - 2u)) | ((i / BX) & 1u); }

// The place of a pixel among the lanes: column c, pair of rows P, row m of the pair. A quarter of the lanes (lanes.h) is a
// pair of rows, with the upper row's 16 pixels first.
static inline u32 lane_of(u32 c, u32 P, u32 m) { return 64u * (P >> 1) + 2u * (c + 16u * m) + (P & 1u); }

// a splat of a bucket (PreparedSlot), with the factor of its opacity's gradient
typedef struct { f32 x, y, cx, cy, cz, exponent, opacity_scale; u32 gid; u16 r, g, b; } slot;

typedef struct {
  hv T, rec, end, dlp[CH];   // of each pixel: transmittance, the colour behind it, how many of the bucket's splats it has, dL/dpixel
  f32 xpix[BX], ypix;        // the pixels' columns and the first row
  const slot *next;          // the bucket's splats that are left, from the back
  int left;
  u8 *opacity;               // where a splat's opacity gradient is, less the camera's first splat
  slot slots[SLOTS];
} half;

typedef struct {
  const u8 *queue_order;
  u32 *work_counter;
  u32 num_work, order_base;
  int shift, batch;
  const u32 *ranges, *point_list, *bucket_offset, *bucket_to_tile, *sampled, *n_contrib, *max_contrib, *out_color, *dlp;
  const u8 *means, *rgbo;
  u8 *grad, *opacity;
  i32 W, H, per_camera;
  divisor horizontal, per_image;
  f32 scale_x, scale_y, scale_conic, scale_color;
  hv rows, rows2, one, top, min_power;
  qv moment, quad;
  nl_ex2_t ex2;
  nl_rcp_t rcp;
} scene;

// A bucket for a half of the warp: the pixels' states at the bucket's end and its splats, last one first. 0 when the queue is empty.
static int claim(const scene *sc, half *h) {
  for (;;) {
    const u32 work = __atomic_fetch_add(sc->work_counter, 1u, __ATOMIC_RELAXED);
    if (work >= sc->num_work) return 0;
    const u32 bucket = work < sc->order_base ? work : NFC_LD(u32, sc->queue_order + 4u * (size_t)(work - sc->order_base));
    const u32 tile_id = sc->bucket_to_tile[bucket];
    if (tile_id == DEAD_BUCKET) continue;
    u32 cam = 0, local_tile = tile_id, tile_x;   // tileCamera
    if (sc->batch) cam = divide(tile_id, sc->per_image, &local_tile);
    const u32 tile_y = divide(local_tile, sc->horizontal, &tile_x);
    const i32 W = sc->W, H = sc->H;
    const u32 px2_count = (u32)W * (u32)((H + 1) >> 1);
    const u32 state_base = sc->batch ? cam * 2u * px2_count : 0u, px2_base = sc->batch ? cam * CH * px2_count : 0u;
    const u32 first_bucket = tile_id == 0 ? 0 : sc->bucket_offset[tile_id - 1];
    const i32 size = 1 << sc->shift, bucket_begin = (i32)((bucket - first_bucket) << sc->shift);
    const u32 begin = sc->ranges[2 * (size_t)tile_id], end = sc->ranges[2 * (size_t)tile_id + 1];
    i32 bucket_end = bucket_begin + size;
    if ((i32)(end - begin) < bucket_end) bucket_end = (i32)(end - begin);
    if ((i32)sc->max_contrib[tile_id] < bucket_end) bucket_end = (i32)sc->max_contrib[tile_id];
    if (bucket_end <= bucket_begin) continue;
    const i32 count = bucket_end - bucket_begin;

    u16 T[NL] NL_ALIGN, ends[NL] NL_ALIGN, dlp[CH][NL] NL_ALIGN, col[CH][NL] NL_ALIGN, pre[CH][NL] NL_ALIGN, bm[NL] NL_ALIGN, inv[NL] NL_ALIGN;
    for (u32 c = 0; c < BX; c++) {
      const i32 x = (i32)(tile_x * BX + c);
      for (u32 P = 0; P < BY / 2; P++) {
        const i32 y = (i32)(tile_y * BY + 2u * P);
        const u32 id = (u32)((y >> 1) * W + x);
        u32 words[2] = {0u, 0u};
        if (x < W && y < H) { words[0] = sc->n_contrib[state_base + 2u * id]; words[1] = sc->n_contrib[state_base + 2u * id + 1u]; }
        const i32 last[2] = {(i32)(words[0] & CONTRIBUTOR_MASK), y + 1 < H ? (i32)(words[1] & CONTRIBUTOR_MASK) : 0};
        const int live[2] = {last[0] > bucket_begin, last[1] > bucket_begin};
        const int behind[2] = {live[0] && last[0] > bucket_begin + size, live[1] && last[1] > bucket_begin + size};
        const u32 *st = sc->sampled + 2u * (size_t)bucket_state_index(bucket * (BX * BY) + 2u * P * BX + c);
        u32 dw[CH], cw[CH];
        for (u32 ch = 0; ch < CH; ch++) {
          dw[ch] = live[0] | live[1] ? sc->dlp[px2_base + ch * px2_count + id] : 0u;
          cw[ch] = behind[0] | behind[1] ? sc->out_color[px2_base + ch * px2_count + id] : 0u;
        }
        for (u32 m = 0; m < 2; m++) {
          const u32 L = lane_of(c, P, m), sx = behind[m] ? st[2 * m] : 0u, sy = behind[m] ? st[2 * m + 1] : 0u;   // unpackBucketState
          T[L] = behind[m] ? (u16)sx : live[m] ? (u16)(words[m] >> CONTRIBUTOR_BITS) : 0;
          pre[0][L] = (u16)(sx >> 16); pre[1][L] = (u16)sy; pre[2][L] = (u16)(sy >> 16);
          const i32 n = last[m] - bucket_begin;
          ends[L] = nfc_f2h_rn(0, (f32)(live[m] ? (n < size ? n : size) : 0));
          for (u32 ch = 0; ch < CH; ch++) {
            dlp[ch][L] = live[m] ? (u16)(dw[ch] >> (16 * m)) : 0;
            col[ch][L] = behind[m] ? (u16)(cw[ch] >> (16 * m)) : 0;
          }
          bm[L] = behind[m] ? 0xffffu : 0u;
          inv[L] = behind[m] ? nl_rcp(T[L]) : 0;
        }
      }
      h->xpix[c] = (f32)x;
    }
    h->ypix = (f32)(i32)(tile_y * BY);
    // the colour behind the bucket for a pixel that has later buckets, and what it gives with dL/dpixel
    const hv invT = hv_load(inv), mask = hv_load(bm), scale = hv_splat(nfc_f2h_rn(0, 128.0f));
    hv rec = hv_splat(0x8000);
    for (u32 ch = 0; ch < CH; ch++) {
      h->dlp[ch] = hv_load(dlp[ch]);
      const hv rest = hv_fma(hv_load(col[ch]), scale, hv_neg(hv_load(pre[ch])));
      rec = hv_fma(hv_and(hv_mul(rest, invT), mask), h->dlp[ch], rec);
    }
    h->rec = rec;
    h->T = hv_load(T);
    h->end = hv_load(ends);

    for (i32 s = 0; s < count; s++) {
      const u32 g = sc->point_list[begin + (u32)(bucket_end - 1 - s)];
      const u8 *m = sc->means + 16u * (size_t)g, *a = sc->rgbo + 8u * (size_t)g;
      slot *o = &h->slots[s];
      const f32 ca = nfc_h2f(0, NFC_LD(u16, m + 8)), cb = nfc_h2f(0, NFC_LD(u16, m + 10)), cc = nfc_h2f(0, NFC_LD(u16, m + 12));
      const f32 pivot = __builtin_fmaxf(-ca, MIN_PIVOT), inv_s = 1.0f / __builtin_sqrtf(pivot), w = -cb * inv_s;   // conicCholesky
      o->x = NFC_LD(f32, m); o->y = NFC_LD(f32, m + 4);
      o->cx = ca; o->cy = cb; o->cz = __builtin_fminf(cc, -(w * w));
      o->gid = g;
      o->r = NFC_LD(u16, a); o->g = NFC_LD(u16, a + 2); o->b = NFC_LD(u16, a + 4);
      o->exponent = nfc_h2f(0, NFC_LD(u16, a + 6));
      const f32 e = -o->exponent * 1.0f;
      o->opacity_scale = sc->scale_color * __builtin_exp2f(e);
    }
    h->next = h->slots;
    h->left = count;
    h->opacity = sc->opacity - (size_t)((u64)(cam * (u32)sc->per_camera) * 4u);
    return 1;
  }
}

// A half without work takes the lower four rows of the other half's bucket, where that one is.
static void take_over(half *e, half *o) {
  hv *ev[3 + CH] = {&e->T, &e->rec, &e->end, &e->dlp[0], &e->dlp[1], &e->dlp[2]};
  hv *ov[3 + CH] = {&o->T, &o->rec, &o->end, &o->dlp[0], &o->dlp[1], &o->dlp[2]};
  for (int i = 0; i < 3 + CH; i++) {
    u16 a[NL] NL_ALIGN, b[NL] NL_ALIGN;
    hv_store(a, *ev[i]); hv_store(b, *ov[i]);
    for (int k = 0; k < NL / 2; k++) a[k] = b[NL / 2 + k];
    if (i == 2) {
      for (int k = NL / 2; k < NL; k++) a[k] = b[k] = 0;
      *ov[i] = hv_load(b);
    }
    *ev[i] = hv_load(a);
  }
  for (int c = 0; c < BX; c++) e->xpix[c] = o->xpix[c];
  e->ypix = o->ypix + (f32)(BY / 2);
  e->next = o->next;
  e->left = o->left;
  e->opacity = o->opacity;
}

static inline void add(u8 *at, f32 v) { if (v != 0.0f) nfc_atomic_add_f(0, at, v); }

// the sum over a tile's four pairs of rows, each sum rounded to a half as the kernel's sums of halves are
static inline qv rows_sum(fv x) {
  qv s = qv_half(qv_add(fv_quarter(x, 0), fv_quarter(x, 1)));
  s = qv_half(qv_add(s, fv_quarter(x, 2)));
  return qv_half(qv_add(s, fv_quarter(x, 3)));
}
// The sums of a tensor-core product with weights of one, for each group of four columns: float 4 * g has group g's.
static inline qv group_sum(qv x) {
  const qv p = qv_add(x, qv_rot(x, 16));   // a column's two rows
  qv a = qv_add(qv_rot(p, 1), p);
  a = qv_add(qv_rot(p, 2), a);
  return qv_add(qv_rot(p, 3), a);
}

// the next splat of a half's bucket, for its 128 pixels
static inline void step(const scene *sc, half *h) {
  const slot *s = h->next++;
  h->left--;
  // the exponents: powerForwardDifference, gatePixel2
  f32 pw[NL] NL_ALIGN;
  const f32 dy0 = s->y - h->ypix, cz = s->cz;
  for (u32 c = 0; c < BX; c++) {
    const f32 dx = s->x - h->xpix[c], H = s->cx * dx, K = s->cy * dx;
    const f32 Y = __builtin_fmaf(cz, dy0, K);
    const f32 first = __builtin_fmaf(dx, H, __builtin_fmaf(dy0, Y + K, s->exponent)), diff = __builtin_fmaf(-2.0f, Y, cz);
    pw[lane_of(c, 0, 0)] = first;
    pw[lane_of(c, 0, 1)] = first + diff;
    for (u32 P = 1; P < BY / 2; P++) {
      const f32 n = 2.0f * (f32)P, p0 = __builtin_fmaf(n * (n - 1.0f), cz, __builtin_fmaf(n, diff, first));
      pw[lane_of(c, P, 0)] = p0;
      pw[lane_of(c, P, 1)] = p0 + __builtin_fmaf(2.0f * n, cz, diff);
    }
  }
  const hv power = hv_of(fv_load(pw));
  const hv live = hv_gt(h->end, hv_splat(nfc_f2h_rn(0, (f32)h->left)));
  const hv valid = hv_and(live, hv_gt(power, sc->min_power));
  const hv alpha = hv_and(hv_ex2(power, valid, &sc->ex2), valid);
  // bucketBlendPixel2
  const hv reci = hv_rcp(hv_sub(sc->one, alpha), &sc->rcp);
  const hv Tn = hv_mul(h->T, reci), T = hv_mux(hv_gt(sc->top, Tn), Tn, sc->top);
  const hv dch = hv_mul(alpha, T);
  const hv color[CH] = {hv_splat(s->r), hv_splat(s->g), hv_splat(s->b)};
  hv delta = hv_neg(h->rec);
  for (int ch = 0; ch < CH; ch++) delta = hv_fma(color[ch], h->dlp[ch], delta);
  h->rec = hv_fma(alpha, delta, h->rec);
  h->T = T;
  const hv d_power = hv_mul(dch, delta);
  // the sums of a column's pixels, and of the columns (bucketReduceGaussian)
  const qv w0 = rows_sum(fv_of(d_power)), w1 = rows_sum(fv_mulh(sc->rows, d_power)), w2 = rows_sum(fv_mulh(sc->rows2, d_power));
  f32 sums[9][32] NL_ALIGN;
  qv_store(sums[0], group_sum(w0));
  qv_store(sums[1], group_sum(qv_mul(w0, sc->moment)));
  qv_store(sums[2], group_sum(w1));
  qv_store(sums[3], group_sum(qv_mul(w1, sc->moment)));
  qv_store(sums[4], group_sum(qv_mul(w0, sc->quad)));
  qv_store(sums[5], group_sum(w2));
  for (int ch = 0; ch < CH; ch++) qv_store(sums[6 + ch], group_sum(rows_sum(fv_of(hv_mul(dch, h->dlp[ch])))));
  f32 mx[4], my[4], ca[4], cb[4], cc[4];
  for (int g = 0; g < 4; g++) {
    const int i = 4 * g;
    const f32 G0 = sums[0][i], G1 = sums[1][i], H0 = sums[2][i], H1 = sums[3][i], G2 = sums[4][i], P0 = sums[5][i];
    const f32 dx = s->x - h->xpix[i];
    const f32 U = __builtin_fmaf(dy0, G0, -H0), V = __builtin_fmaf(dx, G0, G1);
    const f32 yu = s->cy * U, yv = s->cy * V, vg = V + G1, uh = U - H0;
    mx[g] = __builtin_fmaf(s->cx, V, yu);
    my[g] = __builtin_fmaf(cz, U, yv);
    ca[g] = __builtin_fmaf(dx, vg, G2);
    cb[g] = __builtin_fmaf(dy0, V, -__builtin_fmaf(dx, H0, H1));
    cc[g] = __builtin_fmaf(dy0, uh, P0);
  }
#define SUM(a) (((a)[0] + (a)[1]) + ((a)[2] + (a)[3]))
#define SUMS(k) ((sums[k][0] + sums[k][4]) + (sums[k][8] + sums[k][12]))
  u8 *at = sc->grad + 32u * (size_t)s->gid;
  const f32 sx = SUM(mx), sy = SUM(my), sa = SUM(ca), sb = SUM(cb), sc2 = SUM(cc);
  add(at, sx * sc->scale_x);
  add(at + 4, sy * sc->scale_y);
  add(at + 8, sa * sc->scale_conic);
  add(at + 12, sb * sc->scale_conic);
  add(at + 16, sc2 * sc->scale_conic);
  const f32 so = SUMS(0), s0 = SUMS(6), s1 = SUMS(7), s2 = SUMS(8);
  add(h->opacity + 4u * (size_t)s->gid, so * s->opacity_scale);
  add(at + 20, s0 * sc->scale_color);
  add(at + 24, s1 * sc->scale_color);
  add(at + 28, s2 * sc->scale_color);
#undef SUM
#undef SUMS
}

static inline int render_block(const nfc_launch *l, const u32 *block3, const int batch) {
  static const u32 sizes[22] = {48, 8, 8, 4, 4, 16, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 4, 4, 4};
  const nfc_kernel *k = l->k;
  (void)block3;
  if (k->nparams != 22 || l->block[0] != 32 || l->block[1] != 1 || l->block[2] != 1) return 0;
  for (int i = 0; i < 22; i++) if (k->params[2 * i + 1] != sizes[i]) return 0;
  scene sc;
  const u8 *q = NFC_ARG(l, 0);   // BucketQueue: total, order, order_base, image_plan, work_counter, cap
  sc.shift = (int)NFC_LD(u32, NFC_LDP(q + 24) + 4);
  if (sc.shift < 0 || sc.shift > MAX_SHIFT) return 0;
  if (!nl_tables_of(&sc.ex2, &sc.rcp, l)) return 0;
  const u32 total = NFC_LD(u32, NFC_LDP(q)), cap = NFC_LD(u32, q + 40);
  sc.num_work = total < cap ? total : cap;
  sc.queue_order = NFC_LDP(q + 8);
  sc.order_base = NFC_LD(u32, NFC_LDP(q + 16));
  sc.work_counter = (u32 *)NFC_LDP(q + 32);
  sc.batch = batch;
  sc.ranges = (const u32 *)NFC_LDP(NFC_ARG(l, 1));
  sc.point_list = (const u32 *)NFC_LDP(NFC_ARG(l, 2));
  sc.W = NFC_LD(i32, NFC_ARG(l, 3)); sc.H = NFC_LD(i32, NFC_ARG(l, 4));
  const u8 *tg = NFC_ARG(l, 5);
  sc.horizontal = (divisor){NFC_LD(u32, tg), NFC_LD(u32, tg + 4)};
  sc.per_image = (divisor){NFC_LD(u32, tg + 8), NFC_LD(u32, tg + 12)};
  sc.bucket_offset = (const u32 *)NFC_LDP(NFC_ARG(l, 6));
  sc.bucket_to_tile = (const u32 *)NFC_LDP(NFC_ARG(l, 7));
  sc.sampled = (const u32 *)NFC_LDP(NFC_ARG(l, 8));
  sc.means = NFC_LDP(NFC_ARG(l, 9));
  sc.rgbo = NFC_LDP(NFC_ARG(l, 10));
  sc.n_contrib = (const u32 *)NFC_LDP(NFC_ARG(l, 11));
  sc.max_contrib = (const u32 *)NFC_LDP(NFC_ARG(l, 12));
  sc.out_color = (const u32 *)NFC_LDP(NFC_ARG(l, 13));
  sc.dlp = (const u32 *)NFC_LDP(NFC_ARG(l, 14));
  sc.grad = NFC_LDP(NFC_ARG(l, 15));
  sc.opacity = NFC_LDP(NFC_ARG(l, 17));
  sc.per_camera = NFC_LD(i32, NFC_ARG(l, 19));
  // bucketReductionLane: the factors of the sums
  const f32 pair_inv_scale = NFC_LD(f32, NFC_ARG(l, 21));
  f32 fx = -1.0f * (f32)sc.W, fy = -1.0f * (f32)sc.H;
  fx = fx * CONIC_SCALE; fx = fx * MEAN_UNITS;
  fy = fy * CONIC_SCALE; fy = fy * MEAN_UNITS;
  sc.scale_x = fx * pair_inv_scale;
  sc.scale_y = fy * pair_inv_scale;
  sc.scale_conic = CONIC_SCALE * pair_inv_scale;
  sc.scale_color = COLOR_SCALE * pair_inv_scale;
  u16 rows[NL] NL_ALIGN, rows2[NL] NL_ALIGN;
  for (u32 c = 0; c < BX; c++)
    for (u32 P = 0; P < BY / 2; P++)
      for (u32 m = 0; m < 2; m++) {
        const f32 r = (f32)(2u * P + m);
        rows[lane_of(c, P, m)] = nfc_f2h_rn(0, r);
        rows2[lane_of(c, P, m)] = nfc_f2h_rn(0, r * r);
      }
  sc.rows = hv_load(rows); sc.rows2 = hv_load(rows2);
  sc.one = hv_splat(nfc_f2h_rn(0, 1.0f));
  sc.top = hv_splat(nfc_f2h_rn(0, 128.0f));
  sc.min_power = hv_splat(0xc801);   // the half below -8: an exponent takes part from -8 on
  f32 moment[32], quad[32];   // the weights of a column in its group of four: 0 - s and s * s
  for (int j = 0; j < 32; j++) { const f32 w = (f32)(j & 3); moment[j] = -w; quad[j] = w * w; }
  sc.moment = qv_load(moment); sc.quad = qv_load(quad);

  half h[2];
  for (int i = 0; i < 2; i++) {
    h[i].T = h[i].rec = h[i].end = h[i].dlp[0] = h[i].dlp[1] = h[i].dlp[2] = hv_zero();
    h[i].left = 0;
  }
  for (;;) {
    int out[2] = {0, 0};
    for (int i = 0; i < 2; i++) if (h[i].left == 0) out[i] = !claim(&sc, &h[i]);
    if (out[0] && out[1]) return 1;
    if (out[0]) take_over(&h[0], &h[1]);
    if (out[1]) take_over(&h[1], &h[0]);
    for (int run = h[0].left < h[1].left ? h[0].left : h[1].left; run > 0; run--) { step(&sc, &h[0]); step(&sc, &h[1]); }
  }
}

static void begin(const nfc_launch *l) { nl_tables_fill(l); }
static int block_batch(const nfc_launch *l, const u32 *b) { return render_block(l, b, 1); }
static int block_single(const nfc_launch *l, const u32 *b) { return render_block(l, b, 0); }
#define RENDER "__nfcxx_k_renderCUDA__RenderVariant_0_"
NFC_NATIVES({RENDER "true", block_batch, NL_TABLES_BYTES, begin}, {RENDER "false", block_single, NL_TABLES_BYTES, begin});
