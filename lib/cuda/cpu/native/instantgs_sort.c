// InstantGS's key sort (common/radix_sort.cu: sortCountKernel and sortScatterKernel) written by hand for a processor
// (NFCXX_CUDA_NATIVE, docs/notes/cuda-cpu.md). A block is a tile of 4096 keys and 256 threads, one for each digit. The compiled
// kernels find a key's place among the keys of its digit with ten votes of the warp for each key, which is a fiber switch each
// on a processor; a tile is a counting sort here, a key after the other. The results are the kernels': the counts of a tile's
// digits, and the keys of a digit in the order they have in the tile, behind the keys of that digit in the tiles before.
#include "nfcxx_kernel.h"

enum { DIGITS = 256, TILE = 4096, CHUNK_TILES = 16 };

typedef struct {
  const u64 *keys;
  i32 n, base, bit;   // the keys there are, the tile's first one, the digit's lowest bit
  u32 mask;
} tile_t;

static tile_t tile_of(const u8 *keys, const u8 *count, const u8 *cap_bit, u32 block) {
  const u32 observed = NFC_LD(u32, NFC_LDP(count)), cap = NFC_LD(u32, cap_bit);
  const tile_t t = {(const u64 *)NFC_LDP(keys), (i32)(observed < cap ? observed : cap), (i32)block * TILE, NFC_LD(i32, cap_bit + 4),
                    (1u << NFC_LD(i32, cap_bit + 8)) - 1u};
  return t;
}

// sortCountKernel(d_counts, d_chunks, d_keys, d_count, cap, bit, num_bits)
static int count_block(const nfc_launch *l, const u32 *block3) {
  if (l->block[0] != DIGITS || l->block[1] != 1 || l->block[2] != 1) return 0;
  const u8 *a = NFC_ARG(l, 4);
  if (NFC_ARG(l, 5) != a + 4 || NFC_ARG(l, 6) != a + 8) return 0;
  const tile_t t = tile_of(NFC_ARG(l, 2), NFC_ARG(l, 3), a, block3[0]);
  i32 *counts = (i32 *)NFC_LDP(NFC_ARG(l, 0)) + (size_t)block3[0] * DIGITS;
  i32 *chunks = (i32 *)NFC_LDP(NFC_ARG(l, 1)) + (size_t)(block3[0] / CHUNK_TILES) * DIGITS;
  i32 c[DIGITS] = {0};
  const i32 members = t.n - t.base < TILE ? t.n - t.base : TILE;
  for (i32 i = 0; i < members; i++) c[(u32)(t.keys[t.base + i] >> t.bit) & t.mask]++;
  for (u32 d = 0; d < DIGITS; d++) {
    counts[d] = c[d];
    if (c[d] != 0) __atomic_fetch_add(&chunks[d], c[d], __ATOMIC_RELAXED);
  }
  return 1;
}

// sortScatterKernel(d_counts, d_chunks, d_out, d_keys, d_count, cap, bit, num_bits)
static int scatter_block(const nfc_launch *l, const u32 *block3) {
  if (l->block[0] != DIGITS || l->block[1] != 1 || l->block[2] != 1) return 0;
  const u8 *a = NFC_ARG(l, 5);
  if (NFC_ARG(l, 6) != a + 4 || NFC_ARG(l, 7) != a + 8) return 0;
  const tile_t t = tile_of(NFC_ARG(l, 3), NFC_ARG(l, 4), a, block3[0]);
  if (t.base >= t.n) return 1;
  const u32 chunk = block3[0] / CHUNK_TILES;
  const i32 *counts = (const i32 *)NFC_LDP(NFC_ARG(l, 0)) + (size_t)chunk * CHUNK_TILES * DIGITS;
  const i32 *chunks = (const i32 *)NFC_LDP(NFC_ARG(l, 1)) + (size_t)chunk * DIGITS;
  u64 *out = (u64 *)NFC_LDP(NFC_ARG(l, 2));
  i32 at[DIGITS];   // where the next key of a digit goes: behind those of the chunks before and of this chunk's tiles before
  for (u32 d = 0; d < DIGITS; d++) at[d] = chunks[d];
  for (u32 k = chunk * CHUNK_TILES; k < block3[0]; k++, counts += DIGITS)
    for (u32 d = 0; d < DIGITS; d++) at[d] += counts[d];
  const i32 members = t.n - t.base < TILE ? t.n - t.base : TILE;
  for (i32 i = 0; i < members; i++) {
    const u64 key = t.keys[t.base + i];
    out[at[(u32)(key >> t.bit) & t.mask]++] = key;
  }
  return 1;
}

NFC_NATIVES({"__nfcxx_k_radix_sort_sortCountKernel", count_block}, {"__nfcxx_k_radix_sort_sortScatterKernel", scatter_block});
