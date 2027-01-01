// The integer kernels of lib/cuda/cub/device.cu (sums, scans, selection and the radix sort of cub:: calls) written by hand for a
// processor (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md). A block of those kernels has a tile of items; its 256 threads scan them
// with the warp's shuffles and votes and with barriers, which on a processor are fiber switches. Here a tile is a loop. Sums of
// integers do not depend on their order, so the results are the kernels'.
#include "nfcxx_kernel.h"

enum { TILE_THREADS = 256, MAX_TILES = 1024, DIGITS = 16 };

static inline bool tile_block(const nfc_launch *l, u32 nparams) {
  return l->k->nparams == nparams && l->block[0] == TILE_THREADS && l->block[1] == 1 && l->block[2] == 1 && l->grid[1] == 1 && l->grid[2] == 1;
}
// the items of block b: [*begin, end)
static inline i64 tile_of(const nfc_launch *l, u32 b, u32 n_arg, i64 *begin) {
  const i64 n = NFC_LD(i64, NFC_ARG(l, n_arg)), tile = NFC_LD(i64, NFC_ARG(l, n_arg + 1));
  *begin = (i64)b * tile;
  return *begin + tile < n ? *begin + tile : n;
}

// cub_tile_sum<unsigned, unsigned>(in, totals, n, tile)
static int sum_u32(const nfc_launch *l, const u32 *block3) {
  if (!tile_block(l, 4)) return 0;
  const u32 *in = (const u32 *)NFC_LDP(NFC_ARG(l, 0));
  i64 begin;
  const i64 end = tile_of(l, block3[0], 2, &begin);
  u32 acc = 0;
  for (i64 i = begin; i < end; i++) acc += in[i];
  ((u32 *)NFC_LDP(NFC_ARG(l, 1)))[block3[0]] = acc;
  return 1;
}

// cub_tile_sum<long long, unsigned char>(flags, totals, n, tile): the flags that are set
static int sum_flags(const nfc_launch *l, const u32 *block3) {
  if (!tile_block(l, 4)) return 0;
  const u8 *in = NFC_LDP(NFC_ARG(l, 0));
  i64 begin;
  const i64 end = tile_of(l, block3[0], 2, &begin);
  i64 acc = 0;
  for (i64 i = begin; i < end; i++) acc += in[i] != 0;
  ((i64 *)NFC_LDP(NFC_ARG(l, 1)))[block3[0]] = acc;
  return 1;
}

// cub_totals_scan<T>(totals, blocks, sum): one block of 1024 threads
static inline bool totals_block(const nfc_launch *l) {
  return l->k->nparams == 3 && l->block[0] == MAX_TILES && l->block[1] == 1 && l->block[2] == 1 && l->grid[0] == 1 && l->grid[1] == 1 && l->grid[2] == 1;
}
static int totals_u32(const nfc_launch *l, const u32 *block3) {
  (void)block3;
  if (!totals_block(l)) return 0;
  u32 *totals = (u32 *)NFC_LDP(NFC_ARG(l, 0)), *sum = (u32 *)NFC_LDP(NFC_ARG(l, 2)), all = 0;
  const i32 blocks = NFC_LD(i32, NFC_ARG(l, 1));
  for (i32 i = 0; i < blocks && i < MAX_TILES; i++) { const u32 v = totals[i]; totals[i] = all; all += v; }
  if (sum) *sum = all;
  return 1;
}
static int totals_i64(const nfc_launch *l, const u32 *block3) {
  (void)block3;
  if (!totals_block(l)) return 0;
  i64 *totals = (i64 *)NFC_LDP(NFC_ARG(l, 0)), *sum = (i64 *)NFC_LDP(NFC_ARG(l, 2));
  u64 all = 0;
  const i32 blocks = NFC_LD(i32, NFC_ARG(l, 1));
  for (i32 i = 0; i < blocks && i < MAX_TILES; i++) { const u64 v = (u64)totals[i]; totals[i] = (i64)all; all += v; }
  if (sum) *sum = (i64)all;
  return 1;
}

// cub_tile_scan<unsigned>(in, out, totals, n, tile, inclusive); in and out may be the same array
static int scan_u32(const nfc_launch *l, const u32 *block3) {
  if (!tile_block(l, 6)) return 0;
  const u32 *in = (const u32 *)NFC_LDP(NFC_ARG(l, 0));
  u32 *out = (u32 *)NFC_LDP(NFC_ARG(l, 1));
  u32 carry = ((const u32 *)NFC_LDP(NFC_ARG(l, 2)))[block3[0]];
  const bool inclusive = NFC_LD(i32, NFC_ARG(l, 5)) != 0;
  i64 begin;
  const i64 end = tile_of(l, block3[0], 3, &begin);
  for (i64 i = begin; i < end; i++) {
    const u32 v = in[i];
    out[i] = inclusive ? carry + v : carry;
    carry += v;
  }
  return 1;
}

// cub_tile_select(flags, first, out, totals, n, tile): first + i for each item whose flag is set, in order
static int select_flags(const nfc_launch *l, const u32 *block3) {
  if (!tile_block(l, 6)) return 0;
  const u8 *flags = NFC_LDP(NFC_ARG(l, 0));
  const i64 first = NFC_LD(i64, NFC_ARG(l, 1));
  i64 *out = (i64 *)NFC_LDP(NFC_ARG(l, 2));
  i64 carry = ((const i64 *)NFC_LDP(NFC_ARG(l, 3)))[block3[0]], begin;
  const i64 end = tile_of(l, block3[0], 4, &begin);
  for (i64 i = begin; i < end; i++)
    if (flags[i] != 0) out[carry++] = first + i;
  return 1;
}

// cub_radix_count<unsigned>(keys, counts, n, tile, shift, mask, flip): counts[d * blocks + b], the keys of block b with digit d
// (of key ^ flip: all ones for a descending sort)
static int radix_count(const nfc_launch *l, const u32 *block3) {
  if (!tile_block(l, 7)) return 0;
  const u32 *keys = (const u32 *)NFC_LDP(NFC_ARG(l, 0));
  u32 *counts = (u32 *)NFC_LDP(NFC_ARG(l, 1));
  const i32 shift = NFC_LD(i32, NFC_ARG(l, 4));
  const u32 mask = NFC_LD(u32, NFC_ARG(l, 5)), flip = NFC_LD(u32, NFC_ARG(l, 6));
  if (mask >= DIGITS || shift < 0 || shift > 31) return 0;
  i64 begin;
  const i64 end = tile_of(l, block3[0], 2, &begin);
  u32 hist[DIGITS] = {0};
  for (i64 i = begin; i < end; i++) hist[((keys[i] ^ flip) >> shift) & mask]++;
  for (u32 d = 0; d < DIGITS; d++) counts[(i64)d * l->grid[0] + block3[0]] = hist[d];
  return 1;
}

// cub_radix_scatter<unsigned>(keys, vals, okeys, ovals, places, n, tile, shift, mask, flip): places[d * blocks + b] is where the
// first key of block b with digit d goes; the keys of a digit keep their order. vals and ovals are null for a sort of keys alone
static int radix_scatter(const nfc_launch *l, const u32 *block3) {
  if (!tile_block(l, 10)) return 0;
  const u32 *keys = (const u32 *)NFC_LDP(NFC_ARG(l, 0)), *vals = (const u32 *)NFC_LDP(NFC_ARG(l, 1));
  u32 *okeys = (u32 *)NFC_LDP(NFC_ARG(l, 2)), *ovals = (u32 *)NFC_LDP(NFC_ARG(l, 3));
  const u32 *places = (const u32 *)NFC_LDP(NFC_ARG(l, 4));
  const i32 shift = NFC_LD(i32, NFC_ARG(l, 7));
  const u32 mask = NFC_LD(u32, NFC_ARG(l, 8)), flip = NFC_LD(u32, NFC_ARG(l, 9));
  if (mask >= DIGITS || shift < 0 || shift > 31) return 0;
  i64 begin;
  const i64 end = tile_of(l, block3[0], 5, &begin);
  u32 place[DIGITS];
  for (u32 d = 0; d < DIGITS; d++) place[d] = places[(i64)d * l->grid[0] + block3[0]];
  for (i64 i = begin; i < end; i++) {
    const u32 key = keys[i], at = place[((key ^ flip) >> shift) & mask]++;
    okeys[at] = key;
    if (vals) ovals[at] = vals[i];
  }
  return 1;
}

NFC_NATIVES({"__nfcxx_k_cub_tile_sum_unsigned_unsigned", sum_u32}, {"__nfcxx_k_cub_tile_sum_long_long_unsigned_char", sum_flags},
            {"__nfcxx_k_cub_totals_scan_unsigned", totals_u32}, {"__nfcxx_k_cub_totals_scan_long_long", totals_i64},
            {"__nfcxx_k_cub_tile_scan_unsigned", scan_u32}, {"_Z15cub_tile_selectPKhxPxPKxxx", select_flags},
            {"__nfcxx_k_cub_radix_count_unsigned", radix_count}, {"__nfcxx_k_cub_radix_scatter_unsigned", radix_scatter});
