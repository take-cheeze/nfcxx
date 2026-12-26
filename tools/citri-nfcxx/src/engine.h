// A decoder of Qwen3's kind on one GPU: what the kernels (engine.cu) and the loader (weights.cpp) share, and the C API that Ruby calls.
#ifndef NFCLLM_ENGINE_H
#define NFCLLM_ENGINE_H
#include <stddef.h>
#include <stdint.h>

// A quantized matrix is cut into tiles of kTile rows and groups of kGroup columns. A tile has, for each group, the codes of its rows one
// after another and a scale for each row, so a thread that has read 32 inputs uses them for 16 rows.
enum { kTile = 16, kGroup = 32 };
struct Packed {   // codes: bits * kGroup / 32 words a group and row; scales: the upper half of a float
  int rows, cols, tiles, groups, bits;
  uint32_t *codes;
  uint16_t *scales;
};
inline int padded(int n) { return (n + kGroup - 1) / kGroup * kGroup; }

enum { kBF16 = 0, kF16 = 1, kF32 = 2 };
struct Tensor {   // a tensor of a safetensors file, mapped
  void *map;
  size_t map_size;
  const unsigned char *data;
  int dtype, rows, cols;
};
#ifdef __cplusplus
extern "C" {
#endif
const char *nfcllm_map(Tensor *t, const char *path, uint64_t offset, int dtype, int rows, int cols);   // null, or what is wrong
void nfcllm_unmap(Tensor *t);
void nfcllm_row(const Tensor *t, int row, float *out);
// Row i of t becomes row first + i / run * stride + i % run of the matrix of p's shape. Rows that no tensor gives stay as they are.
void nfcllm_pack(const Tensor *t, const Packed *p, uint32_t *codes, uint16_t *scales, int first, int run, int stride);
// The k largest of n logits, the largest first and of equals the first, after the penalties for the tokens of `recent` (each once): a
// positive logit is divided by `repetition` and a negative one multiplied by it, then `presence` is subtracted. Returns how many there are.
int nfcllm_top(const float *logits, int n, const int *recent, int recent_count, double presence, double repetition, int k, int *ids, float *values);

typedef struct nfcllm nfcllm;
// ints: hidden, layers, heads, key heads, head dim, feed-forward, vocabulary, context, batch, bits of the layers, bits of the head
nfcllm *nfcllm_open(const int *ints, double eps, double theta);
// layer -1: 0 the embedding, 1 the last norm, 2 the head. Others: the order of Slot in engine.cu. Returns 0, or -1 (nfcllm_error)
int nfcllm_load(nfcllm *m, int layer, int slot, const char *path, uint64_t offset, int dtype, int rows, int cols);
// Runs ids at positions pos and on. With logits, the last token's logits come back (the vocabulary's floats).
int nfcllm_eval(nfcllm *m, const int *ids, int count, int pos, float *logits);
const char *nfcllm_error(nfcllm *m);
void nfcllm_close(nfcllm *m);
#ifdef __cplusplus
}
#endif
#endif
