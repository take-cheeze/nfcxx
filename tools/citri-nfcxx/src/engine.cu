// The kernels of a decoder of Qwen3's kind and the order they run in. CUDA source: nfcxx builds it for Vulkan (docs/notes/cuda-vulkan.md).
// The kernels have no warp operations, so they are right on a device with subgroups of any size.
//
// Rows of activations are padded to 32 floats. All kernels take `rows` tokens at once: a prompt goes through in batches, a decoded token
// is a batch of one.
#include <cuda_runtime.h>
#include <cuda_fp16.h>

#include "engine.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

constexpr int kThreads = 64, kChunk = 128;

// What a product does besides y = W x. A launch waits for the one before it, so what can be a part of one is.
enum Kind {
  kAdd,         // y += W x
  kNormed,      // y = W n, n = x / rms(x) * norm: the threads read all of x anyway, and the root goes to the result
  kGated        // u * silu(g) of the rows of W n, which are kTile / 2 of g and as many of u by turns
};

// The product for B tokens. A block computes one tile of rows; its threads share the columns.
template <int BITS, int B, int KIND>
__global__ void matmul(float *__restrict__ y, const float *__restrict__ x, const float *__restrict__ norm, const uint32_t *__restrict__ codes,
                       const uint16_t *__restrict__ scales, float eps, int width, int groups, int in, int out, int first) {
  constexpr int kNorms = KIND == kAdd ? 0 : B, kRows = KIND == kGated ? kTile / 2 : kTile, kSums = B * kTile + kNorms;
  __shared__ float part[kSums][kThreads];
  constexpr int kParts = 8 / BITS;   // of a byte. A device makes a float of a byte in one instruction
  constexpr unsigned kMask = BITS == 4 ? 0x0f0f0f0fu : 0xffffffffu;
  constexpr float kZero = (float)(1 << (BITS - 1));
  const int tile = blockIdx.x, token = first + blockIdx.y * B, me = threadIdx.x;
  float sum[kSums];
  #pragma unroll
  for (int i = 0; i < kSums; i++) sum[i] = 0.0f;
  for (int g = me; g < groups; g += kThreads) {
    float v[B * kGroup], whole[B];
    const float *__restrict__ weight = norm + (size_t)g * kGroup;   // an index of 64 bits: loads next to each other become one
    #pragma unroll
    for (int b = 0; b < B; b++) {
      float s = 0.0f, squares = 0.0f;
      #pragma unroll
      for (int j = 0; j < kGroup; j++) {
        float a = x[(size_t)(token + b) * in + g * kGroup + j];
        if (KIND != kAdd) {
          squares += a * a;
          a *= weight[j];
        }
        v[b * kGroup + j] = a;
        s += a;
      }
      whole[b] = s * kZero;
      if (KIND != kAdd) sum[B * kTile + b] += squares;
    }
    const size_t at = ((size_t)tile * groups + g) * kTile;
    #pragma unroll
    for (int r = 0; r < kTile; r++) {
      float dot[B];
      #pragma unroll
      for (int b = 0; b < B; b++) dot[b] = 0.0f;
      #pragma unroll
      for (int w = 0; w < BITS; w++) {
        const unsigned word = codes[(at + r) * BITS + w];
        #pragma unroll
        for (int h = 0; h < kParts; h++) {
          const unsigned bytes = (word >> (h * BITS)) & kMask;
          #pragma unroll
          for (int j = 0; j < 4; j++) {
            const float c = (float)((bytes >> (j * 8)) & 255u);
            #pragma unroll
            for (int b = 0; b < B; b++) dot[b] += c * v[b * kGroup + (w * 4 + j) * kParts + h];
          }
        }
      }
      const float scale = __uint_as_float((unsigned)scales[at + r] << 16);
      #pragma unroll
      for (int b = 0; b < B; b++) sum[b * kTile + r] += (dot[b] - whole[b]) * scale;
    }
  }
  #pragma unroll
  for (int i = 0; i < kSums; i++) part[i][me] = sum[i];
  __syncthreads();
  if (me < B * kRows) {
    const int b = me / kRows, r = me % kRows;
    float s = 0.0f, u = 0.0f, squares = 0.0f;
    for (int i = 0; i < kThreads; i++) {
      s += part[b * kTile + r][i];
      if (KIND == kGated) u += part[b * kTile + kRows + r][i];
      if (KIND != kAdd) squares += part[B * kTile + b][i];
    }
    float *to = y + (size_t)(token + b) * out + tile * kRows + r;
    if (KIND == kAdd) *to += s;
    else {
      const float f = 1.0f / sqrtf(squares / (float)width + eps);
      s *= f;
      *to = KIND == kGated ? u * f * s / (1.0f + expf(-s)) : s;
    }
  }
}

// Of a token's queries, keys and values, [q heads][k heads][v heads][dim]: norms the queries and turns them by their position, and puts the
// keys, treated likewise, and the values into the cache, [head][position][dim]. angles: for each token the cosines of the dim / 2 pairs,
// then the sines.
__global__ void place(float *__restrict__ qkv, half *__restrict__ keys, half *__restrict__ values, const float *__restrict__ q_norm,
                      const float *__restrict__ k_norm, const float *__restrict__ angles, float eps, int heads, int key_heads, int dim, int context,
                      int pos) {
  __shared__ float part[kThreads];
  const int half_dim = dim / 2, me = threadIdx.x, token = blockIdx.y, head = blockIdx.x, key = head - heads;
  const size_t row = ((size_t)token * (heads + 2 * key_heads) + head) * dim, value = row + (size_t)key_heads * dim;
  const size_t to = ((size_t)key * context + pos + token) * dim;
  float s = 0.0f;
  for (int i = me; i < dim; i += kThreads) s += qkv[row + i] * qkv[row + i];
  part[me] = s;
  __syncthreads();
  s = 0.0f;
  for (int i = 0; i < kThreads; i++) s += part[i];
  const float f = 1.0f / sqrtf(s / (float)dim + eps);
  const float *norm = key < 0 ? q_norm : k_norm;
  for (int i = me; i < half_dim; i += kThreads) {
    const float c = angles[(size_t)token * dim + i], n = angles[(size_t)token * dim + half_dim + i];
    const float a = qkv[row + i] * f * norm[i], b = qkv[row + half_dim + i] * f * norm[half_dim + i];
    const float turned_a = a * c - b * n, turned_b = b * c + a * n;
    if (key < 0) {
      qkv[row + i] = turned_a;
      qkv[row + half_dim + i] = turned_b;
    } else {
      keys[to + i] = __float2half(turned_a);
      keys[to + half_dim + i] = __float2half(turned_b);
      values[to + i] = __float2half(qkv[value + i]);
      values[to + half_dim + i] = __float2half(qkv[value + half_dim + i]);
    }
  }
}

// Attention of one head to kChunk positions: the softmax and the weighted sum of these alone, with the largest score and the sum of the
// weights, from which `gather` makes the softmax of all of them. So no buffer grows with the context times the heads times the tokens.
__global__ void attend(float *__restrict__ part, float *__restrict__ stat, const float *__restrict__ q, const half *__restrict__ keys,
                       const half *__restrict__ values, int heads, int per_key, int dim, int context, int pos, int stride, float scale) {
  __shared__ float weight[kChunk];
  __shared__ float top, total;
  const int me = threadIdx.x, chunk = blockIdx.x, head = blockIdx.y, token = blockIdx.z, chunks = gridDim.x;
  const int start = chunk * kChunk, count = min(kChunk, pos + token + 1 - start);
  const size_t slot = ((size_t)token * heads + head) * chunks + chunk;
  if (count <= 0) {   // after the token
    if (me == 0) { stat[slot * 2] = 0.0f; stat[slot * 2 + 1] = 0.0f; }
    return;
  }
  const size_t from = ((size_t)(head / per_key) * context + start) * dim, row = (size_t)token * stride + head * dim;
  if (me < count) {
    float s = 0.0f;
    const float *__restrict__ a = q + row;
    const half *__restrict__ b = keys + from + (size_t)me * dim;
    for (size_t i = 0; i < (size_t)dim; i += 8)
#pragma unroll
      for (int j = 0; j < 8; j++) s += a[i + j] * __half2float(b[i + j]);
    weight[me] = s * scale;
  }
  __syncthreads();
  if (me == 0) {
    float m = weight[0];
    for (int i = 1; i < count; i++) m = fmaxf(m, weight[i]);
    top = m;
  }
  __syncthreads();
  if (me < count) weight[me] = expf(weight[me] - top);
  __syncthreads();
  if (me == 0) {
    float s = 0.0f;
    for (int i = 0; i < count; i++) s += weight[i];
    total = s;
    stat[slot * 2] = top;
    stat[slot * 2 + 1] = s;
  }
  for (int d = me; d < dim; d += kChunk) {
    float s = 0.0f;
    for (int i = 0; i < count; i++) s += weight[i] * __half2float(values[from + (size_t)i * dim + d]);
    part[slot * dim + d] = s;
  }
}
__global__ void gather(float *__restrict__ out, const float *__restrict__ part, const float *__restrict__ stat, int heads, int dim, int chunks, int pos) {
  const int me = threadIdx.x, head = blockIdx.x, token = blockIdx.y, used = (pos + token) / kChunk + 1;
  const size_t slot = ((size_t)token * heads + head) * chunks;
  float top = stat[slot * 2], total = 0.0f;
  for (int c = 1; c < used; c++) top = fmaxf(top, stat[(slot + c) * 2]);
  for (int c = 0; c < used; c++) total += stat[(slot + c) * 2 + 1] * expf(stat[(slot + c) * 2] - top);
  for (int d = me; d < dim; d += kThreads) {
    float s = 0.0f;
    for (int c = 0; c < used; c++) s += part[(slot + c) * dim + d] * expf(stat[(slot + c) * 2] - top);
    out[((size_t)token * heads + head) * dim + d] = s / total;
  }
}

enum Slot { kNorm1, kQ, kK, kV, kO, kNorm2, kGate, kUp, kDown, kQNorm, kKNorm, kSlots };
// Matrices with the same input are one on the device: the queries', keys' and values' rows one after another, those of the gate and of what
// it gates by turns
enum Mat { kQKV, kOut, kGateUp, kDownMat, kMats };
struct Layer {
  float *norms[kSlots];
  Packed mats[kMats];
  half *keys, *values;
  std::vector<uint32_t> codes[kMats];   // the host's, until all the parts are there
  std::vector<uint16_t> scales[kMats];
  unsigned loaded;   // a bit for each slot
};

struct nfcllm {
  int hidden, layers, heads, key_heads, dim, ff, vocab, context, batch, bits, head_bits;
  float eps;
  std::vector<double> frequencies;
  std::vector<Layer> layer;
  Tensor embedding = {};
  float *last_norm = nullptr;
  Packed head = {};
  // the activations of a batch
  float *x = nullptr, *qkv = nullptr, *att = nullptr, *u = nullptr, *angles = nullptr;
  float *part = nullptr, *stat = nullptr, *logits = nullptr;
  std::vector<void *> owned;
  std::string error;

  bool ok(cudaError_t e, const char *what) {
    if (e == cudaSuccess) return true;
    if (error.empty()) error = std::string(what) + ": " + cudaGetErrorString(e);
    return false;
  }
  template <typename T> bool alloc(T *&p, size_t n, const char *what) {
    void *q = nullptr;
    if (!ok(cudaMalloc(&q, n * sizeof(T)), what)) return false;
    owned.push_back(q);
    p = static_cast<T *>(q);
    return true;
  }
  bool up_load(void *to, const void *from, size_t n, const char *what) { return ok(cudaMemcpy(to, from, n, cudaMemcpyHostToDevice), what); }
};

static bool allocate(nfcllm &m) {
  const size_t t = (size_t)m.batch, chunks = (size_t)(m.context + kChunk - 1) / kChunk;
  const size_t h = (size_t)padded(m.hidden), f = (size_t)padded(m.ff), qd = (size_t)(m.heads * m.dim), kd = (size_t)(m.key_heads * m.dim);
  if (!m.alloc(m.x, t * h, "activations") || !m.alloc(m.qkv, t * (qd + 2 * kd), "activations") || !m.alloc(m.att, t * qd, "activations") ||
      !m.alloc(m.u, t * f, "activations") || !m.alloc(m.angles, t * (size_t)m.dim, "activations") ||
      !m.alloc(m.part, t * (size_t)m.heads * chunks * (size_t)m.dim, "the attention's parts") ||
      !m.alloc(m.stat, t * (size_t)m.heads * chunks * 2, "the attention's parts") || !m.alloc(m.logits, (size_t)padded(m.vocab), "logits"))
    return false;
  for (Layer &l : m.layer)
    if (!m.alloc(l.keys, kd * (size_t)m.context, "the key cache") || !m.alloc(l.values, kd * (size_t)m.context, "the value cache")) return false;
  return true;
}

extern "C" nfcllm *nfcllm_open(const int *n, double eps, double theta) {
  nfcllm *m = new nfcllm();
  m->hidden = n[0]; m->layers = n[1]; m->heads = n[2]; m->key_heads = n[3]; m->dim = n[4]; m->ff = n[5]; m->vocab = n[6];
  m->context = n[7]; m->batch = n[8]; m->bits = n[9]; m->head_bits = n[10];
  m->eps = (float)eps;
  for (int i = 0; i < 9; i++) if (n[i] < 1) { m->error = "a size below 1"; return m; }
  if (m->heads % m->key_heads || m->dim % 8 || (m->heads * m->dim) % kGroup || (m->key_heads * m->dim) % kGroup) { m->error = "heads of a shape that is not supported"; return m; }
  if ((m->bits != 4 && m->bits != 8) || (m->head_bits != 4 && m->head_bits != 8)) { m->error = "bits must be 4 or 8"; return m; }
  for (int i = 0; i < m->dim; i += 2) m->frequencies.push_back(1.0 / std::pow(theta, (double)i / m->dim));
  m->layer.resize((size_t)m->layers);   // zeros
  int devices = 0;
  if (cudaGetDeviceCount(&devices) != cudaSuccess || devices == 0) { m->error = "no GPU that the kernels can run on"; return m; }
  allocate(*m);
  return m;
}
extern "C" const char *nfcllm_error(nfcllm *m) { return m->error.empty() ? nullptr : m->error.c_str(); }
extern "C" void nfcllm_close(nfcllm *m) {
  if (!m) return;
  cudaDeviceSynchronize();
  for (void *p : m->owned) cudaFree(p);
  nfcllm_unmap(&m->embedding);
  delete m;
}

static bool load_vector(nfcllm &m, float *&to, const Tensor &t) {
  std::vector<float> v((size_t)t.cols);
  nfcllm_row(&t, 0, v.data());
  return m.alloc(to, v.size(), "a norm") && m.up_load(to, v.data(), v.size() * 4, "a norm");
}
static Packed shape(int rows, int cols, int bits) { return {rows, cols, (rows + kTile - 1) / kTile, padded(cols) / kGroup, bits, nullptr, nullptr}; }
static size_t groups_of(const Packed &p) { return (size_t)p.tiles * (size_t)p.groups * kTile; }
static bool send(nfcllm &m, Packed &to, const Packed &p, const std::vector<uint32_t> &codes, const std::vector<uint16_t> &scales) {
  to = p;
  return m.alloc(to.codes, codes.size(), "weights") && m.alloc(to.scales, scales.size(), "weights") &&
         m.up_load(to.codes, codes.data(), codes.size() * 4, "weights") && m.up_load(to.scales, scales.data(), scales.size() * 2, "weights");
}
static bool load_matrix(nfcllm &m, Packed &to, const Tensor &t, int bits) {
  Packed p = shape(t.rows, t.cols, bits);
  std::vector<uint32_t> codes(groups_of(p) * (size_t)bits);
  std::vector<uint16_t> scales(groups_of(p));
  nfcllm_pack(&t, &p, codes.data(), scales.data(), 0, kTile, kTile);
  return send(m, to, p, codes, scales);
}
// A slot's rows to their place in the matrix they are a part of
static bool load_part(nfcllm &m, Layer &l, int slot, const Tensor &t) {
  const int q = m.heads * m.dim, k = m.key_heads * m.dim;
  const int mat = slot <= kV ? kQKV : slot == kO ? kOut : slot == kDown ? kDownMat : kGateUp;
  const Packed p = mat == kQKV ? shape(q + 2 * k, m.hidden, m.bits) : mat == kGateUp ? shape(2 * padded(m.ff), m.hidden, m.bits) : shape(t.rows, t.cols, m.bits);
  std::vector<uint32_t> &codes = l.codes[mat];
  std::vector<uint16_t> &scales = l.scales[mat];
  codes.resize(groups_of(p) * (size_t)m.bits);
  scales.resize(groups_of(p));
  const int first = slot == kK ? q : slot == kV ? q + k : slot == kUp ? kTile / 2 : 0, run = mat == kGateUp ? kTile / 2 : kTile;
  nfcllm_pack(&t, &p, codes.data(), scales.data(), first, run, kTile);
  const unsigned parts = mat == kQKV ? 1u << kQ | 1u << kK | 1u << kV : mat == kGateUp ? 1u << kGate | 1u << kUp : 1u << slot;
  if (((l.loaded | 1u << slot) & parts) != parts) return true;
  const bool good = send(m, l.mats[mat], p, codes, scales);
  std::vector<uint32_t>().swap(codes);
  std::vector<uint16_t>().swap(scales);
  return good;
}
extern "C" int nfcllm_load(nfcllm *m, int layer, int slot, const char *path, uint64_t offset, int dtype, int rows, int cols) {
  if (!m->error.empty()) return -1;
  const int h = m->hidden, q = m->heads * m->dim, k = m->key_heads * m->dim, f = m->ff;
  const int want[kSlots][2] = {{1, h}, {q, h}, {k, h}, {k, h}, {h, q}, {1, h}, {f, h}, {f, h}, {h, f}, {1, m->dim}, {1, m->dim}};
  const int top[3][2] = {{m->vocab, h}, {1, h}, {m->vocab, h}};
  if (layer < -1 || layer >= m->layers || slot < 0 || slot >= (layer < 0 ? 3 : (int)kSlots)) { m->error = "no such tensor"; return -1; }
  const int *w = layer < 0 ? top[slot] : want[slot];
  if (rows != w[0] || cols != w[1]) { m->error = "a tensor whose shape is not the configuration's"; return -1; }
  Tensor t;
  if (const char *e = nfcllm_map(&t, path, offset, dtype, rows, cols)) { m->error = e; return -1; }
  bool good;
  if (layer < 0 && slot == 0) {   // the embedding stays in the file: a token needs one row of it
    nfcllm_unmap(&m->embedding);
    m->embedding = t;
    return 0;
  }
  if (layer < 0) good = slot == 1 ? load_vector(*m, m->last_norm, t) : load_matrix(*m, m->head, t, m->head_bits);
  else {
    Layer &l = m->layer[(size_t)layer];
    if (l.loaded >> slot & 1u) { m->error = "a tensor that is loaded already"; nfcllm_unmap(&t); return -1; }
    good = slot == kNorm1 || slot == kNorm2 || slot == kQNorm || slot == kKNorm ? load_vector(*m, l.norms[slot], t) : load_part(*m, l, slot, t);
    if (good) l.loaded |= 1u << slot;
  }
  nfcllm_unmap(&t);
  return good ? 0 : -1;
}

template <int BITS, int KIND> static void launch(nfcllm &m, float *y, const float *x, const float *norm, const Packed &w, int out, int rows) {
  const int in = padded(w.cols), wide = rows / 4, rest = rows % 4;
  if (wide) matmul<BITS, 4, KIND><<<dim3(w.tiles, wide), kThreads>>>(y, x, norm, w.codes, w.scales, m.eps, w.cols, w.groups, in, out, 0);
  if (rest) matmul<BITS, 1, KIND><<<dim3(w.tiles, rest), kThreads>>>(y, x, norm, w.codes, w.scales, m.eps, w.cols, w.groups, in, out, wide * 4);
}
template <int KIND> static void multiply(nfcllm &m, float *y, const float *x, const float *norm, const Packed &w, int out, int rows) {
  if (w.bits == 4) launch<4, KIND>(m, y, x, norm, w, out, rows);
  else launch<8, KIND>(m, y, x, norm, w, out, rows);
}

static bool run_batch(nfcllm &m, const int *ids, int rows, int pos, bool logits) {
  const int h = padded(m.hidden), f = padded(m.ff), half_dim = m.dim / 2;
  std::vector<float> in((size_t)rows * (size_t)h, 0.0f), angles((size_t)rows * (size_t)m.dim);
  for (int t = 0; t < rows; t++) {
    nfcllm_row(&m.embedding, ids[t], &in[(size_t)t * (size_t)h]);
    for (int i = 0; i < half_dim; i++) {
      const double a = (double)(pos + t) * m.frequencies[(size_t)i];
      angles[(size_t)(t * m.dim + i)] = (float)std::cos(a);
      angles[(size_t)(t * m.dim + half_dim + i)] = (float)std::sin(a);
    }
  }
  if (!m.up_load(m.x, in.data(), in.size() * 4, "the batch") || !m.up_load(m.angles, angles.data(), angles.size() * 4, "the batch")) return false;
  const int chunks = (pos + rows - 1) / kChunk + 1;
  const float scale = (float)(1.0 / std::sqrt((double)m.dim));
  const int wide = (m.heads + 2 * m.key_heads) * m.dim;
  for (Layer &l : m.layer) {
    multiply<kNormed>(m, m.qkv, m.x, l.norms[kNorm1], l.mats[kQKV], wide, rows);
    place<<<dim3(m.heads + m.key_heads, rows), kThreads>>>(m.qkv, l.keys, l.values, l.norms[kQNorm], l.norms[kKNorm], m.angles, m.eps, m.heads, m.key_heads, m.dim, m.context, pos);
    attend<<<dim3(chunks, m.heads, rows), kChunk>>>(m.part, m.stat, m.qkv, l.keys, l.values, m.heads, m.heads / m.key_heads, m.dim, m.context, pos, wide, scale);
    gather<<<dim3(m.heads, rows), kThreads>>>(m.att, m.part, m.stat, m.heads, m.dim, chunks, pos);
    multiply<kAdd>(m, m.x, m.att, nullptr, l.mats[kOut], h, rows);
    multiply<kGated>(m, m.u, m.x, l.norms[kNorm2], l.mats[kGateUp], f, rows);
    multiply<kAdd>(m, m.x, m.u, nullptr, l.mats[kDownMat], h, rows);
  }
  if (logits) multiply<kNormed>(m, m.logits, m.x + (size_t)(rows - 1) * (size_t)h, m.last_norm, m.head, padded(m.vocab), 1);
  return m.ok(cudaGetLastError(), "a launch");
}

extern "C" int nfcllm_eval(nfcllm *m, const int *ids, int count, int pos, float *logits) {
  m->error.clear();   // a refused call leaves the model as it was
  if (!m->embedding.data || !m->last_norm || !m->head.codes) m->error = "the weights are not loaded";
  for (const Layer &l : m->layer)
    if (l.loaded != (1u << kSlots) - 1u) m->error = "the weights are not loaded";
  if (count < 1 || pos < 0 || count > m->context - pos) m->error = "tokens outside the context";
  for (int i = 0; i < count && m->error.empty(); i++) if (ids[i] < 0 || ids[i] >= m->vocab) m->error = "a token outside the vocabulary";
  if (!m->error.empty()) return -1;
  for (int at = 0; at < count; at += m->batch) {
    const int rows = count - at < m->batch ? count - at : m->batch;
    if (!run_batch(*m, ids + at, rows, pos + at, logits && at + rows == count)) return -1;
  }
  if (logits) return m->ok(cudaMemcpy(logits, m->logits, (size_t)m->vocab * 4, cudaMemcpyDeviceToHost), "the logits") ? 0 : -1;
  return m->ok(cudaDeviceSynchronize(), "the batch") ? 0 : -1;
}
