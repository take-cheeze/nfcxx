// instantgs_forward.c: InstantGS's forward render kernel written by hand (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md).
//
// The kernel is renderCUDA<Variant> of instantgs/rasterizer/forward.cu (github.com/jonggul2/InstantGS at e2a14b9, Apache-2.0): a
// block is a tile of 16 x 8 pixels, and each of its threads blends the tile's splats front to back for one pixel, in halves. Here
// the 128 pixels are the lanes of vectors (lanes.h), and one splat is blended for all of them at a time. Every operation rounds as
// the kernel's does, and the order of a pixel's operations is the kernel's, so the results are the compiled kernel's bit for bit.
//
// What is here is the tile that is rendered whole (renderTile). A tile that is split among blocks (renderTileSplits: the first
// num_workers blocks of a launch) is left to the compiled kernel, and so is a tile with more splats than a pixel can count.
#include "lanes.h"

enum { BX = 16, BY = 8, CH = 3 };
enum { kTraining, kTrainingBatch, kRender, kRenderFP16 };
#define NO_TILE_SPLIT 0xfffffff0u
#define CONTRIBUTOR_MASK 0x1ffffu
#define DEAD_BUCKET 0xffffffffu
#define COLOR_FLUSH 64u
#define MIN_PIVOT 5.9604644775390625e-08f

typedef struct { u32 d, reciprocal; } divisor;
static inline u32 divide(u32 x, divisor by, u32 *rem) {
  const u32 q = (u32)(((u64)x * by.reciprocal) >> 32), r = x - q * by.d;
  *rem = r >= by.d ? r - by.d : r;
  return q + (r >= by.d);
}

// the place of a pixel among the lanes: four rows of the tile to a vector, a pixel's four rows next to each other
static inline u32 lane_x(u32 l) { return (l >> 2) & 15u; }
static inline u32 lane_y(u32 l) { return (l >> 6) * 4u + (l & 3u); }

// a splat for the tile: for each row of pixels the exponent at the splat's centre line and the offset along the row, the slope
// along the row, and the colour
typedef struct { u32 peak[4], offs[4]; u16 slope, r, g, b; } splat;

typedef struct {
  hv T, cr, cg, cb;       // transmittance and colour since the last flush
  fv tr, tg, tb;          // colour before it
  hv run;                 // the pixels that still blend
  hv last_lo, last_hi;    // the last splat that a pixel took, 1 for the first: two halves of a number
  hv lx, stop, min_power;
  nl_ex2_t ex2;           // the table of 2^x
} pixels;

// n splats (16, or fewer at the end of a round) for the pixels that run; `member` is the place of the first one in the tile
static inline void blend_chunk(pixels *p, const splat *s, const int n, const u32 member, const int training) {
  const int step = n == 16 ? 4 : 2;
  const hv run = p->run;
  hv brk = hv_zero(), lastk = hv_zero(), skip = hv_zero();
  hv T = p->T, cr = p->cr, cg = p->cg, cb = p->cb;
  for (int j = 0; j < n; j++) {
    if (j % step == 0) {   // a pixel whose transmittance is at the threshold takes no more of the chunk
      brk = hv_or(brk, hv_not(hv_gt(T, p->stop)));
      if (!hv_any(hv_andn(run, brk))) break;
    }
    const hv u = hv_fma(hv_splat(s[j].slope), p->lx, hv_quads(s[j].offs));
    const hv power = hv_fma(hv_neg(u), u, hv_quads(s[j].peak));
    skip = hv_gt(p->min_power, power);
    const hv take = hv_andn(hv_andn(run, brk), skip);
    const hv w = hv_mul(T, hv_ex2(power, take, &p->ex2));
    cr = hv_mux(take, hv_fma(hv_splat(s[j].r), w, cr), cr);
    cg = hv_mux(take, hv_fma(hv_splat(s[j].g), w, cg), cg);
    cb = hv_mux(take, hv_fma(hv_splat(s[j].b), w, cb), cb);
    T = hv_mux(take, hv_sub(T, w), T);
    lastk = hv_mux(take, hv_splat((u16)(j + 1)), lastk);
  }
  p->T = T; p->cr = cr; p->cg = cg; p->cb = cb;
  const hv stopped = hv_not(hv_gt(T, p->stop));
  // training: a pixel is done when it stopped, unless the chunk's last splat was the one it took last (the next chunk ends it then)
  const hv done = training ? hv_andn(stopped, hv_eq16(lastk, hv_splat((u16)n))) : hv_or(brk, hv_and(skip, stopped));
  p->run = hv_andn(run, done);
  const hv took = hv_not(hv_eq16(lastk, hv_zero()));
  const u32 lo = member & 0xffffu, hi = member >> 16;
  p->last_lo = hv_mux(took, hv_add16(hv_splat((u16)lo), lastk), p->last_lo);
  const hv carry = lo + (u32)n > 0xffffu ? hv_eq16(lastk, hv_splat((u16)n)) : hv_zero();   // member + lastk is 0x10000 more
  p->last_hi = hv_mux(took, hv_mux(carry, hv_splat((u16)(hi + 1)), hv_splat((u16)hi)), p->last_hi);
}

typedef struct {
  const u8 *means;        // Mean2DConicOpacity: float2 xy, half2 conic_ab, half2 conic_c_opacity
  const u8 *rgbo;         // RGBOpacity: half2 rg, half2 bo
  const u32 *point_list;
  f32 ref2x, ref2y;       // the tile's centre, doubled
} scene;

// the splats of a round: `chunk` of them from point_list[at], and one that does nothing when that is an odd number
static inline int fetch_round(splat *s, const scene *sc, const u32 at, const int chunk) {
  for (int j = 0; j < chunk; j++) {
    const u8 *m = sc->means + 16u * (size_t)sc->point_list[at + (u32)j], *a = sc->rgbo + 8u * (size_t)sc->point_list[at + (u32)j];
    const f32 x = NFC_LD(f32, m), y = NFC_LD(f32, m + 4);
    const f32 ca = nfc_h2f(0, NFC_LD(u16, m + 8)), cb = nfc_h2f(0, NFC_LD(u16, m + 10)), cc = nfc_h2f(0, NFC_LD(u16, m + 12));
    const f32 exponent = nfc_h2f(0, NFC_LD(u16, a + 6));
    // conicCholesky, tileCholeskyTerms
    const f32 pivot = __builtin_fmaxf(-ca, MIN_PIVOT), inv_s = 1.0f / __builtin_sqrtf(pivot), w = -cb * inv_s, slope = pivot * inv_s;
    const f32 t = __builtin_sqrtf(__builtin_fmaxf(__builtin_fmaf(-w, w, -cc), 0.0f));
    const f32 ex = __builtin_fmaf(2.0f, x, -sc->ref2x), ey = __builtin_fmaf(2.0f, y, -sc->ref2y);
    const f32 wey = w * ey, tey = t * ey;
    const f32 u = -0.5f * __builtin_fmaf(slope, ex, wey), v = -0.5f * tey;
    f32 f[32] NL_ALIGN;   // storeRows
    for (int r = 0; r < BY; r++) {
      const f32 ly = (f32)(r - BY / 2), vr = __builtin_fmaf(t, ly, v);
      f[r] = __builtin_fmaf(-vr, vr, exponent);
      f[8 + r] = __builtin_fmaf(w, ly, u);
    }
    f[16] = slope;
    for (int i = 17; i < 32; i++) f[i] = 0.0f;
    u16 h[32];
    nl_f2h(h, f, 32);
    for (int q = 0; q < 4; q++) {
      s[j].peak[q] = (u32)h[2 * q] | (u32)h[2 * q + 1] << 16;
      s[j].offs[q] = (u32)h[8 + 2 * q] | (u32)h[8 + 2 * q + 1] << 16;
    }
    s[j].slope = h[16];
    s[j].r = NFC_LD(u16, a); s[j].g = NFC_LD(u16, a + 2); s[j].b = NFC_LD(u16, a + 4);
  }
  if (chunk & 1) {
    for (int q = 0; q < 4; q++) { s[chunk].peak[q] = 0xfc00fc00u; s[chunk].offs[q] = 0; }   // -infinity: below every threshold
    s[chunk].slope = s[chunk].r = s[chunk].g = s[chunk].b = 0;
  }
  return (chunk + 1) & ~1;
}

static inline u32 bucket_state_index(u32 i) { return (i & ~(2u * BX - 1u)) | ((i << 1) & (2u * BX - 2u)) | ((i / BX) & 1u); }
static inline u8 quantize_u8(u16 h) {
  const f32 x = nfc_saturatef(0, nfc_h2f(0, h));
  return (u8)nfc_f2u32((f64)__builtin_fmaf(x, 255.0f, 0.5f));
}

static inline int render_block(const nfc_launch *l, const u32 *block3, const int variant) {
  static const u32 sizes[16] = {88, 8, 8, 8, 8, 8, 4, 4, 16, 8, 8, 8, 8, 8, 8, 80};
  const nfc_kernel *k = l->k;
  if (k->nparams != 16 || l->block[0] != BX || l->block[1] != BY || l->block[2] != 1 || l->grid[1] != 1 || l->grid[2] != 1) return 0;
  for (int i = 0; i < 16; i++) if (k->params[2 * i + 1] != sizes[i]) return 0;
  const int training = variant == kTraining || variant == kTrainingBatch, batch = variant == kTrainingBatch;
  const u8 *ts = NFC_ARG(l, 0);
  const u32 *split_first = (const u32 *)NFC_LDP(ts);
  const i32 num_workers = NFC_LD(i32, ts + 80);
  const u32 linear = block3[0];
  if ((i32)linear < num_workers) return 0;   // a block that renders parts of split tiles
  // orderedTile
  const u8 *to = NFC_ARG(l, 15);
  u32 tile_id = linear - (u32)num_workers;
  if (NFC_LDP(to)) {
    const divisor cameras = {NFC_LD(u32, to + 64), NFC_LD(u32, to + 68)};
    u32 cam;
    const u32 rank = divide(tile_id, cameras, &cam);
    const u32 *order = (const u32 *)NFC_LDP(to + 8 * (cam < 8 ? cam : 0));
    tile_id = cam * NFC_LD(u32, to + 72) + order[rank];
  }
  const u32 word = split_first[tile_id];
  if (word < NO_TILE_SPLIT) return 1;   // a split tile: other blocks render it
  const u32 *ranges = (const u32 *)NFC_LDP(NFC_ARG(l, 1));
  const u32 begin = ranges[2 * tile_id], end = ranges[2 * tile_id + 1];
  const i32 count = (i32)(end - begin);
  if (training && (u32)count >= CONTRIBUTOR_MASK) return 0;   // (the compiled kernel records the fault)
  const int shift = (int)(word & 15u);
  const u32 bucket_mask = training ? (1u << shift) - 1u : 0u;
  const u32 *bucket_offset = (const u32 *)NFC_LDP(NFC_ARG(l, 3));
  u32 *bucket_to_tile = (u32 *)NFC_LDP(NFC_ARG(l, 4));
  u32 *sampled = (u32 *)NFC_LDP(NFC_ARG(l, 5));
  const i32 W = NFC_LD(i32, NFC_ARG(l, 6)), H = NFC_LD(i32, NFC_ARG(l, 7));
  const u8 *tg = NFC_ARG(l, 8);
  const divisor horizontal = {NFC_LD(u32, tg), NFC_LD(u32, tg + 4)}, per_image = {NFC_LD(u32, tg + 8), NFC_LD(u32, tg + 12)};
  u32 *n_contrib = (u32 *)NFC_LDP(NFC_ARG(l, 11)), *max_contrib = (u32 *)NFC_LDP(NFC_ARG(l, 12));
  const f32 *bg = (const f32 *)NFC_LDP(NFC_ARG(l, 13));
  u8 *out = NFC_LDP(NFC_ARG(l, 14));

  // tilePixel
  u32 cam = 0, local_tile = tile_id, tile_x;
  if (batch) cam = divide(tile_id, per_image, &local_tile);
  const u32 tile_y = divide(local_tile, horizontal, &tile_x);
  const u32 plane = (u32)W * (u32)(training ? 2 * ((H + 1) >> 1) : H);
  u32 state_id[NL], color_id[NL];
  u16 inside[NL] NL_ALIGN, lx[NL] NL_ALIGN;
  for (u32 i = 0; i < NL; i++) {
    const u32 px = tile_x * BX + lane_x(i), py = tile_y * BY + lane_y(i);
    const u32 id = training ? 2u * ((u32)W * (py >> 1) + px) + (py & 1u) : (u32)W * py + px;
    color_id[i] = batch ? cam * CH * plane + id : id;
    state_id[i] = batch ? cam * plane + id : id;
    inside[i] = px < (u32)W && py < (u32)H ? 0xffffu : 0u;
    lx[i] = nfc_f2h_rn(0, (f32)((i32)lane_x(i) - BX / 2));
  }
  const u32 first_bucket = training ? (tile_id == 0 ? 0 : bucket_offset[tile_id - 1]) : 0u;

  // startBlend, renderWalk
  pixels p;
  if (!nl_ex2_of(&p.ex2, l)) return 0;
  p.T = hv_splat(nfc_f2h_rn(0, 128.0f));
  p.cr = p.cg = p.cb = p.last_lo = p.last_hi = hv_zero();
  p.tr = p.tg = p.tb = fv_zero();
  p.run = hv_load(inside);
  p.lx = hv_load(lx);
  p.stop = hv_splat(nfc_f2h_rn(0, __builtin_fminf(128.0f / 8192.0f / 1.0f, 65504.0f)));
  p.min_power = hv_splat(nfc_f2h_rn(0, -8.0f));

  const scene sc = {NFC_LDP(NFC_ARG(l, 9)), NFC_LDP(NFC_ARG(l, 10)), (const u32 *)NFC_LDP(NFC_ARG(l, 2)),
                    2.0f * (f32)(tile_x * BX + BX / 2), 2.0f * (f32)(tile_y * BY + BY / 2)};
  const u32 exit_mask = training ? (bucket_mask & (COLOR_FLUSH - 1u)) : COLOR_FLUSH - 1u;
  const int rounds = (count + NL - 1) / NL;
  u32 slot = first_bucket;
  int todo = count;
  splat s[NL + 1];
  for (int i = 0; i < rounds && (i == 0 || hv_any(p.run)); i++, todo -= NL) {
    const int pair_limit = fetch_round(s, &sc, begin + (u32)i * NL, todo < NL ? todo : NL);
    for (int j = 0; j < pair_limit && hv_any(p.run); j += 16) {
      const u32 depth = (u32)(i * NL + j);
      if (depth != 0 && (depth & exit_mask) == 0u) {
        const fv er = fv_add(p.tr, fv_of(p.cr)), eg = fv_add(p.tg, fv_of(p.cg)), eb = fv_add(p.tb, fv_of(p.cb));
        if ((depth & (COLOR_FLUSH - 1u)) == 0u) {
          // flushColor. For a pixel that is done, too: its sum is the same with the parts added now or at the end.
          p.tr = er; p.tg = eg; p.tb = eb;
          p.cr = p.cg = p.cb = hv_zero();
        }
        if (training && (depth & bucket_mask) == 0u) {   // storeBucketState, for the pixels that run
          u16 T[NL] NL_ALIGN, r[NL] NL_ALIGN, g[NL] NL_ALIGN, b[NL] NL_ALIGN, run[NL] NL_ALIGN;
          hv_store(T, p.T); hv_store(r, hv_of(er)); hv_store(g, hv_of(eg)); hv_store(b, hv_of(eb)); hv_store(run, p.run);
          for (u32 q = 0; q < NL; q++) {
            if (!run[q]) continue;
            u32 *o = sampled + 2u * (size_t)bucket_state_index(slot * NL + lane_y(q) * BX + lane_x(q));
            o[0] = (u32)T[q] | (u32)r[q] << 16;
            o[1] = (u32)g[q] | (u32)b[q] << 16;
          }
          slot++;
        }
      }
      blend_chunk(&p, s + j, pair_limit - j < 16 ? pair_limit - j : 16, (u32)(i * NL + j), training);
    }
  }

  // blendedColor, storeTile
  f32 cr[NL] NL_ALIGN, cg[NL] NL_ALIGN, cb[NL] NL_ALIGN;
  u16 T[NL] NL_ALIGN, lo[NL] NL_ALIGN, hi[NL] NL_ALIGN;
  fv_store(cr, fv_add(p.tr, fv_of(p.cr))); fv_store(cg, fv_add(p.tg, fv_of(p.cg))); fv_store(cb, fv_add(p.tb, fv_of(p.cb)));
  hv_store(T, p.T); hv_store(lo, p.last_lo); hv_store(hi, p.last_hi);
  const f32 bgr = bg[0], bgg = bg[1], bgb = bg[2];
  u32 deepest = 0;
  for (u32 q = 0; q < NL; q++) {
    if (!inside[q]) continue;
    const f32 t = nfc_h2f(0, T[q]) * 0x1p-7f;
    const f32 c[CH] = {cr[q] * 0x1p-7f + t * bgr, cg[q] * 0x1p-7f + t * bgg, cb[q] * 0x1p-7f + t * bgb};   // storePixel
    if (training) {
      const u32 last = (u32)lo[q] | (u32)hi[q] << 16, packed = last < CONTRIBUTOR_MASK ? last : CONTRIBUTOR_MASK;
      n_contrib[state_id[q]] = packed | (u32)T[q] << 17;
      if (packed > deepest) deepest = packed;
    }
    for (u32 ch = 0; ch < CH; ch++) {
      const u16 h = nfc_f2h_rn(0, c[ch]);
      if (variant == kRender) out[ch * plane + color_id[q]] = quantize_u8(h);
      else NFC_ST(u16, out + 2u * (size_t)(ch * plane + color_id[q]), h);
    }
  }
  if (training) {
    max_contrib[tile_id] = deepest;
    const u32 buckets = ((u32)count + bucket_mask) >> shift, live = (deepest + bucket_mask) >> shift;   // writeBucketTiles
    for (u32 b = 0; b < buckets; b++) bucket_to_tile[first_bucket + b] = b < live ? tile_id : DEAD_BUCKET;
  }
  return 1;
}

static void begin(const nfc_launch *l) { nl_ex2_fill(l); }
static int block_training(const nfc_launch *l, const u32 *b) { return render_block(l, b, kTraining); }
static int block_training_batch(const nfc_launch *l, const u32 *b) { return render_block(l, b, kTrainingBatch); }
static int block_render(const nfc_launch *l, const u32 *b) { return render_block(l, b, kRender); }
static int block_render_fp16(const nfc_launch *l, const u32 *b) { return render_block(l, b, kRenderFP16); }
#define RENDER "__nfcxx_k_renderCUDA__FORWARD_Variant_"
NFC_NATIVES({RENDER "0", block_training, NL_EX2_BYTES, begin}, {RENDER "1", block_training_batch, NL_EX2_BYTES, begin},
            {RENDER "2", block_render, NL_EX2_BYTES, begin}, {RENDER "3", block_render_fp16, NL_EX2_BYTES, begin});
