// InstantGS's identifyTileRangesAndRankTies (rasterizer/binning.cu) written by hand for a processor (NFCXX_CUDA_NATIVE,
// docs/notes/cuda-cpu.md). The kernel walks the sorted pairs of a tile and a splat 32 at a time, a warp for each 32: it writes
// where a tile's pairs begin and end, and puts the pairs whose sorted bits are equal (a run of ties) in the order of their depth
// bits and splats, which it finds with votes, shuffles and matches of the warp: 80 operations of the warp for a thread. Here the
// 32 pairs of a warp are arrays, and what a vote gives is a loop over them. Each step is the kernel's, so the results are too
// (also for the lanes past the last pair, which the kernel takes for pairs of all ones).
#include "nfcxx_kernel.h"

enum { LANES = 32, THREADS = 256, DEPTH_BITS = 8 };

typedef struct { u32 x, y; } pair_t;   // a key: its low and its high word

typedef struct {
  const pair_t *keys;
  u32 *point_list;
  pair_t *ranges;
  u32 count, num_tiles, low_mask, tie_max;
  int depth_bit;
} bin_t;

static inline pair_t key_at(const bin_t *b, u32 i) { const pair_t none = {~0u, ~0u}; return i < b->count ? b->keys[i] : none; }
static inline u32 payload(const bin_t *b, pair_t k) { return (k.x & b->low_mask) | (k.y & ~b->low_mask); }
static inline u32 depth_of(const bin_t *b, pair_t k) { return (k.x >> b->depth_bit) & ((1u << DEPTH_BITS) - 1u); }
static inline bool sorted_equal(const bin_t *b, pair_t k, u32 ref_lo, u32 ref_tile) {
  return (k.y & b->low_mask) == ref_tile && (k.x ^ ref_lo) <= b->tie_max;
}

// The pairs of another 32 that are in a lane's run (part): how many come before the lane's pair. before: those of an equal depth
// and splat count too (they are earlier pairs).
static u32 rank_among(const bin_t *b, const pair_t *k, u32 part, u32 depth, u32 splat, bool before) {
  u32 rank = 0;
  for (u32 g = part; g; g &= g - 1) {
    const u32 j = (u32)__builtin_ctz(g), d = depth_of(b, k[j]), p = payload(b, k[j]);
    rank += d < depth || (d == depth && (p < splat || (p == splat && before)));
  }
  return rank;
}

static void chunk(const bin_t *b, u32 base) {
  pair_t key[LANES];
  u32 splat[LANES], tile[LANES], depth[LANES], tie_prev = 0, tie_next = 0;
  for (u32 l = 0; l < LANES; l++) {
    const u32 idx = base + l;
    const bool in = idx < b->count;
    const pair_t none = {~0u, ~0u};
    key[l] = key_at(b, idx);
    const pair_t prev = in ? b->keys[idx - (idx != 0u)] : none, next = in ? b->keys[idx + 1u < b->count ? idx + 1u : b->count - 1u] : none;
    splat[l] = payload(b, key[l]);
    tile[l] = key[l].y & b->low_mask;
    depth[l] = depth_of(b, key[l]);
    if (tile[l] >= b->num_tiles) continue;
    if (idx == 0u || (prev.y & b->low_mask) != tile[l]) b->ranges[tile[l]].x = idx;
    else tie_prev |= (u32)((prev.x ^ key[l].x) <= b->tie_max) << l;
    if (idx + 1u == b->count || (next.y & b->low_mask) != tile[l]) b->ranges[tile[l]].y = idx + 1u;
    else tie_next |= (u32)((next.x ^ key[l].x) <= b->tie_max) << l;
  }
  const u32 tied = tie_prev | tie_next;
  u32 slot[LANES];
  for (u32 l = 0; l < LANES; l++) slot[l] = base + l;
  if (tied) {
    const u32 heads = ~tie_prev | 1u;   // the lanes that start a run
    u32 run[LANES], rank[LANES], start[LANES];
    for (u32 l = 0; l < LANES; l++) {
      const u32 upto = 0xffffffffu >> (31u - l), head = 31u - (u32)__builtin_clz(heads & upto), later = heads & ~upto, self = 1u << l;
      run[l] = tied >> l & 1u ? ((later & (0u - later)) - 1u) & (0u - (1u << head)) : 0u;
      start[l] = base + head;
      u32 r = 0;   // the lanes of the run before this one: a smaller depth, or the same and a smaller splat, or both the same and an earlier lane
      for (u32 g = run[l] & ~self; g; g &= g - 1) {
        const u32 j = (u32)__builtin_ctz(g);
        r += depth[j] < depth[l] || (depth[j] == depth[l] && (splat[j] < splat[l] || (splat[j] == splat[l] && j < l)));
      }
      rank[l] = r;
    }
    if (tie_prev & 1u) {   // the run of lane 0 goes on before the warp
      const u32 ref_lo = key[0].x, ref_tile = tile[0];
      for (u32 c = base; c > 0u;) {
        c -= LANES;
        const pair_t *k = b->keys + c;
        u32 m = 0;
        for (u32 j = 0; j < LANES; j++) m |= (u32)sorted_equal(b, k[j], ref_lo, ref_tile) << j;
        for (u32 l = 0; l < LANES; l++) {
          if (!(tied >> l & 1u) || (heads & (0xffffffffu >> (31u - l))) != 1u) continue;   // not in the first run
          rank[l] += rank_among(b, k, m, depth[l], splat[l], true);
          start[l] = c + (LANES - (u32)__builtin_popcount(m));
        }
        if (m != 0xffffffffu) break;
      }
    }
    if (tie_next >> 31) {   // the run of lane 31 goes on after the warp
      const u32 ref_lo = key[31].x, ref_tile = tile[31];
      for (u32 c = base + LANES; c < b->count; c += LANES) {
        pair_t k[LANES];
        u32 m = 0;
        for (u32 j = 0; j < LANES; j++) { k[j] = key_at(b, c + j); m |= (u32)sorted_equal(b, k[j], ref_lo, ref_tile) << j; }
        for (u32 l = 0; l < LANES; l++)
          if (run[l] >> 31) rank[l] += rank_among(b, k, m, depth[l], splat[l], false);
        if (m != 0xffffffffu) break;
      }
    }
    for (u32 l = 0; l < LANES; l++)
      if (tied >> l & 1u) slot[l] = start[l] + rank[l];
  }
  for (u32 l = 0; l < LANES && base + l < b->count; l++) b->point_list[slot[l]] = splat[l];
}

// identifyTileRangesAndRankTies(d_count, cap, num_tiles, packed_begin_bit, low_mask, tie_max, point_list_keys_ids, point_list, ranges)
static int ranges_block(const nfc_launch *l, const u32 *block3) {
  if (l->k->nparams != 9 || l->block[0] != THREADS || l->block[1] != 1 || l->block[2] != 1 || l->grid[1] != 1 || l->grid[2] != 1) return 0;
  const u8 *d_count = NFC_LDP(NFC_ARG(l, 0));
  const u32 cap = NFC_LD(u32, NFC_ARG(l, 1));
  u32 count = cap;
  if (d_count) { const u32 observed = NFC_LD(u32, d_count); count = observed < cap ? observed : cap; }
  const bin_t b = {(const pair_t *)NFC_LDP(NFC_ARG(l, 6)), (u32 *)NFC_LDP(NFC_ARG(l, 7)), (pair_t *)NFC_LDP(NFC_ARG(l, 8)), count,
                   (u32)NFC_LD(i32, NFC_ARG(l, 2)), NFC_LD(u32, NFC_ARG(l, 4)), NFC_LD(u32, NFC_ARG(l, 5)), NFC_LD(i32, NFC_ARG(l, 3))};
  if (NFC_LD(i32, NFC_ARG(l, 2)) < 0) return 0;
  const u32 stride = l->grid[0] * THREADS;
  for (u32 w = 0; w < THREADS / LANES; w++)
    for (u64 base = (u64)block3[0] * THREADS + w * LANES; base < count; base += stride) chunk(&b, (u32)base);
  return 1;
}

NFC_NATIVES({"_Z29identifyTileRangesAndRankTiesPKjjiijjPKyPjP5uint2", ranges_block});
