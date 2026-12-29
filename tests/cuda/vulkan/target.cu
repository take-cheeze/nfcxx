// The Vulkan target's own cases (tests/cuda/vulkan/run.sh). Each kernel is one that was wrong once; the host computes the
// same values and compares.
#include <cuda_runtime.h>
#include <algorithm>
#include <cfenv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr unsigned N = 4096;

// A bool constant that the IR writes as 0x1 (it was read as false).
__global__ void flags(const int *in, int *out, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  bool any = false;
  int low = 0;
  for (int j = i; j < n; j += n / 4) {
    low = any ? (in[j] < low ? in[j] : low) : in[j];
    any = true;
  }
  out[i] = any ? low : -1;
}

// An index cut from 64 bits (NVIDIA's compiler made a wrong address of it, and the device was lost).
__global__ void pack(const unsigned long long *__restrict__ low, const unsigned *__restrict__ high, unsigned long long *__restrict__ out,
                     const unsigned *__restrict__ count) {
  const unsigned j = blockIdx.x * blockDim.x + threadIdx.x;
  if (j >= *count) return;
  const unsigned i = (unsigned)low[j];
  out[j] = ((unsigned long long)high[i] << 32) | i;
}

// A vote that ends a loop, and a test of the same condition after it (no end with the output of spirv-opt).
__global__ void rank_in_warp(const unsigned *in, unsigned *out) {
  const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
  unsigned v = in[i], same = v * 2654435761u, rank = 0;
  while (__any_sync(0xffffffffu, same != 0u)) {
    const int src = same != 0u ? __ffs((int)same) - 1 : 0;
    const unsigned w = __shfl_sync(0xffffffffu, v, src);
    if (same != 0u) {
      rank += w < v || (w == v && ((i >> src) & 1u) != 0u);
      same &= same - 1u;
    }
  }
  out[i] = rank;
}

// Arguments that are too long for push constants: one is read where it is, the other is changed, so it needs its copy.
struct Table { int count; short step[3]; unsigned char tag[6]; long long base[40]; int *out; };
__global__ void look_up(const Table t, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i < n) t.out[i] = (int)t.base[i % t.count] + t.step[i % 3] + t.tag[i % 6];
}
__global__ void look_up_changed(Table t, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  t.base[i % t.count] += i;
  if (i < n) t.out[i] = (int)t.base[i % t.count] + t.step[i % 3] + t.tag[i % 6];
}

// A Float64 square root, to the nearest value at both ends of the range too (Vulkan promises a float's precision).
// NFCXX_NO_DOUBLE: for a device without double (tests/cuda/metal).
#ifndef NFCXX_NO_DOUBLE
__global__ void roots(const double *in, double *out) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  out[i] = sqrt(in[i]);
}
#endif

// Work for some milliseconds, and a word for the host to watch.
__global__ void churn(unsigned *p, int rounds) {
  unsigned v = p[threadIdx.x];
  for (int i = 0; i < rounds; i++) v = v * 1664525u + 1013904223u + (v >> 13);
  p[threadIdx.x] = v;
}
__global__ void ring(unsigned *word, unsigned v) { if (threadIdx.x == 0) *word = v; }

// Launched by its address, from a file of another compiler (host.cpp).
__global__ void put(int *p, int v) { p[blockIdx.x * blockDim.x + threadIdx.x] = v; }
cudaError_t from_host(const void *kernel, int *p, int v);

// Directed rounding (Mesa takes double(float(d)) for d, and so rounded to the nearest), and the floor of a product rounded down.
__global__ void rounded(const float *x, const float *y, const float *z, float *out) {
  const unsigned i = blockIdx.x * blockDim.x + threadIdx.x;
  const float a = x[i], b = y[i], c = z[i];
  out[i] = __fmaf_rd(a, b, c);
  out[N + i] = __fadd_rd(a, b);
  out[2 * N + i] = __fsub_rd(a, b);
  out[3 * N + i] = __fadd_ru(a, b);
  out[4 * N + i] = __fsub_ru(a, b);
  out[5 * N + i] = floorf(__fmaf_rd(a, b, c));
}

// Tensor cores' products in a loop, of whole numbers: operand B set before it (its shuffles are made there), set before it on two paths,
// and changed in it. 16 x 8 x 8, a warp each; the host does the same.
__device__ void mma(float (&c)[4], unsigned a0, unsigned a1, unsigned b) {
  asm volatile("mma.sync.aligned.m16n8k8.row.col.f32.f16.f16.f32 {%0, %1, %2, %3}, {%4, %5}, {%6}, {%7, %7, %7, %7};"
               : "=f"(c[0]), "=f"(c[1]), "=f"(c[2]), "=f"(c[3]) : "r"(a0), "r"(a1), "r"(b), "f"(0.0f));
}
__global__ void products(const unsigned *a, const unsigned *b, float *out, int turns, int how) {
  const unsigned lane = threadIdx.x, w = blockIdx.x;
  unsigned v = b[w * 32 + lane];
  if (how == 1 && w % 2 == 1) v = b[(w - 1) * 32 + lane];
  float sum[4] = {0, 0, 0, 0};
  for (int k = 0; k < turns; k++) {
    float c[4];
    mma(c, a[(k * 2) * 32 + lane], a[(k * 2 + 1) * 32 + lane], v);
    for (int i = 0; i < 4; i++) sum[i] += c[i];
    if (how == 2) v = b[((w + k + 1) % 8) * 32 + lane];
  }
  for (int i = 0; i < 4; i++) out[(w * 32 + lane) * 4 + i] = sum[i];
}

static int failed = 0;
static void check(const char *name, unsigned wrong) {
  const cudaError_t e = cudaGetLastError();
  printf("%s: %s, %u wrong\n", name, cudaGetErrorString(e), wrong);
  failed |= e != cudaSuccess || wrong != 0;
}
template <typename T> static T *up(const std::vector<T> &v) {
  T *p;
  if (cudaMalloc(&p, v.size() * sizeof(T)) || cudaMemcpy(p, v.data(), v.size() * sizeof(T), cudaMemcpyHostToDevice)) return nullptr;
  return p;
}
template <typename T> static std::vector<T> down(const T *p, unsigned n) {
  std::vector<T> v(n);
  cudaMemcpy(v.data(), p, n * sizeof(T), cudaMemcpyDeviceToHost);
  return v;
}

int main() {
  int devices = 0;
  if (cudaGetDeviceCount(&devices) != cudaSuccess || devices == 0) { puts("no device"); return 77; }
  unsigned wrong = 0;
  {
    std::vector<int> in(N);
    for (unsigned i = 0; i < N; i++) in[i] = (int)(i * 7919u % 10007u);
    int *a = up(in), *b = up(std::vector<int>(N));
    flags<<<N / 256, 256>>>(a, b, (int)N);
    const auto r = down(b, N);
    for (unsigned i = 0; i < N; i++) {
      int low = in[i];
      for (unsigned j = i; j < N; j += N / 4) low = in[j] < low ? in[j] : low;
      wrong += r[i] != low;
    }
    check("bool constants", wrong);
  }
  {
    const unsigned n = N - 96;
    std::vector<unsigned long long> low(N, 7);
    std::vector<unsigned> high(N);
    for (unsigned i = 0; i < n; i++) low[i] = n - 1 - i;
    for (unsigned i = 0; i < N; i++) high[i] = i * 31;
    unsigned long long *o = up(std::vector<unsigned long long>(N));
    pack<<<N / 256, 256>>>(up(low), up(high), o, up(std::vector<unsigned>{n}));
    const auto r = down(o, N);
    wrong = 0;
    for (unsigned i = 0; i < N; i++) wrong += r[i] != (i < n ? (unsigned long long)high[n - 1 - i] << 32 | (n - 1 - i) : 0);
    check("an index cut from 64 bits", wrong);
  }
  {
    std::vector<unsigned> in(N);
    for (unsigned i = 0; i < N; i++) in[i] = i * 7919 % 11;
    unsigned *o = up(std::vector<unsigned>(N));
    rank_in_warp<<<N / 256, 256>>>(up(in), o);
    const auto r = down(o, N);
    wrong = 0;
    for (unsigned i = 0; i < N; i++) {
      const unsigned v = in[i], set = v * 2654435761u, warp = i / 32 * 32;
      unsigned rank = 0;
      for (unsigned s = 0; s < 32; s++)
        if (set >> s & 1u) rank += in[warp + s] < v || (in[warp + s] == v && ((i >> s) & 1u));
      wrong += r[i] != rank;
    }
    check("a vote and its condition", wrong);
  }
  {
    Table t = {};
    t.count = 37;
    for (int i = 0; i < 40; i++) t.base[i] = i * 1000 - 5000;
    for (int i = 0; i < 3; i++) t.step[i] = (short)(i * 100 - 150);
    for (int i = 0; i < 6; i++) t.tag[i] = (unsigned char)(250 - i);
    for (int changed = 0; changed < 2; changed++) {
      t.out = up(std::vector<int>(N));
      if (changed) look_up_changed<<<N / 256, 256>>>(t, (int)N);
      else look_up<<<N / 256, 256>>>(t, (int)N);
      const auto r = down(t.out, N);
      wrong = 0;
      for (int i = 0; i < (int)N; i++) wrong += r[i] != (int)t.base[i % 37] + (changed ? i : 0) + t.step[i % 3] + t.tag[i % 6];
      check(changed ? "a long argument that is changed" : "a long argument", wrong);
    }
  }
#ifndef NFCXX_NO_DOUBLE
  {
    std::vector<double> in(N);
    unsigned long long s = 1;
    for (unsigned i = 0; i < N; i++) {   // every exponent, from the subnormals to infinity
      s = s * 6364136223846793005ull + 1442695040888963407ull;
      const unsigned long long bits = ((unsigned long long)(i % 2048) << 52) | (s >> 12);
      std::memcpy(&in[i], &bits, 8);
    }
    in[0] = 0.0; in[1] = -1.0; in[2] = 4.0; in[3] = 1e-320;
    double *o = up(std::vector<double>(N));
    roots<<<N / 256, 256>>>(up(in), o);
    const auto r = down(o, N);
    wrong = 0;
    for (unsigned i = 0; i < N; i++) wrong += !(r[i] == std::sqrt(in[i]) || (r[i] != r[i] && !(in[i] >= 0.0)));
    check("Float64 square roots", wrong);
  }
#endif
  {
    int *p = up(std::vector<int>(64));
    const cudaError_t e = from_host((const void *)put, p, 7), none = from_host((const void *)main, p, 1);
    wrong = (e != cudaSuccess) + (none != cudaErrorInvalidDeviceFunction);
    cudaGetLastError();
    for (int x : down(p, 64)) wrong += x != 7;
    check("a launch from plain C++", wrong);
  }
  {
    int *p = up(std::vector<int>(8)), local = 0;
    char *host = nullptr;
    void *word = nullptr;
    cudaHostAlloc((void **)&host, 64, cudaHostAllocMapped);
    cudaHostGetDevicePointer(&word, host, 0);
    cudaPointerAttributes d, h, m, u;
    wrong = cudaPointerGetAttributes(&d, p + 3) || cudaPointerGetAttributes(&h, host + 5) || cudaPointerGetAttributes(&m, word) || cudaPointerGetAttributes(&u, &local);
    wrong += d.type != cudaMemoryTypeDevice || d.devicePointer != p + 3 || d.hostPointer;
    wrong += h.type != cudaMemoryTypeHost || h.hostPointer != host + 5 || h.devicePointer != (char *)word + 5 || m.hostPointer != host;
    wrong += u.type != cudaMemoryTypeUnregistered;
    const char *name = nfcxx_vk_kernel_name((const void *)put);
    wrong += !name || !std::strstr(name, "put") || nfcxx_vk_kernel_name(&local) != nullptr;
    cudaGetLastError();
    check("what a pointer is", wrong);
  }
  {
    // Launches made while the device is busy start without another call of the program (they waited for one).
    unsigned *busy = up(std::vector<unsigned>(32, 1)), *host = nullptr, *word = nullptr;
    int *p = up(std::vector<int>(64));
    cudaHostAlloc(&host, sizeof *host, cudaHostAllocMapped);
    cudaHostGetDevicePointer((void **)&word, host, 0);
    churn<<<1, 32>>>(busy, 1);   // (the first launch of a kernel compiles it, which starts what was launched before)
    put<<<2, 32>>>(p, 3);
    ring<<<1, 32>>>(word, 1u);
    cudaDeviceSynchronize();
    churn<<<1, 32>>>(busy, 2000000);
    put<<<2, 32>>>(p, 3);
    ring<<<1, 32>>>(word, 5u);
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (*(volatile unsigned *)host != 5u && std::chrono::steady_clock::now() < end) {}
    check("a word that the host watches", *(volatile unsigned *)host != 5u);
  }
  {
    std::vector<float> x(N), y(N), z(N);
    unsigned seed = 1;
    auto word = [&] { return seed = seed * 1664525u + 1013904223u; };
    auto value = [&](int span) { return std::ldexp((float)(int)((word() >> 7) - (1 << 24)), (int)(word() >> 16) % span - 24); };   // (sums of more than 53 bits below)
    for (unsigned i = 0; i < N; i++) {
      x[i] = value(8), y[i] = value(8), z[i] = value(12);
      if (i % 8 == 0) z[i] = -(float)((double)x[i] * y[i]) + (float)(i % 5);   // near a whole number
      if (i % 8 == 2) z[i] = std::ldexp(z[i], i % 16 == 2 ? 80 : -80), y[i] = std::ldexp(y[i], i % 32 < 16 ? 60 : -60);
      if (i % 8 == 1) x[i] = (float)(int)(i % 64) - 32, y[i] = (float)(int)(i % 9) - 4, z[i] = 3.0f;   // exact
    }
    const float edge[] = {0.0f, -0.0f, INFINITY, -INFINITY, 3.4028235e38f, -3.4028235e38f, 1.17549435e-38f, 1.0f};
    for (unsigned i = 0; i < 64; i++) x[i] = edge[i / 8], y[i] = edge[i % 8], z[i] = 1.0f;
    float *o = up(std::vector<float>(6 * N));
    rounded<<<N / 256, 256>>>(up(x), up(y), up(z), o);
    const auto r = down(o, 6 * N);
    auto same = [](float a, float b) { return a == b || (a != a && b != b); };
    const char *names[] = {"fma down", "sum down", "difference down", "sum up", "difference up", "floor of an fma down"};
    for (unsigned k = 0; k < 6; k++) {
      wrong = 0;
      std::fesetround(k == 3 || k == 4 ? FE_UPWARD : FE_DOWNWARD);
      for (unsigned i = 0; i < N; i++) {
        volatile float a = x[i], b = y[i], c = z[i];
        volatile float e = k == 0 || k == 5 ? std::fma(a, b, c) : k == 1 || k == 3 ? a + b : a - b;
        wrong += !same(r[k * N + i], k == 5 ? std::floor((float)e) : (float)e);
      }
      std::fesetround(FE_TONEAREST);
      check(names[k], wrong);
    }
  }
  {
    constexpr unsigned W = 8, T = 5;
    auto half = [](int v) {   // a whole number, |v| < 16, as fp16
      if (!v) return 0u;
      unsigned m = v < 0 ? -v : v, e = 0;
      while (m >> (e + 1)) e++;
      return (v < 0 ? 0x8000u : 0u) | (e + 15) << 10 | ((m << (10 - e)) & 0x3ff);
    };
    std::vector<int> av(T * 2 * 32 * 2), bv(W * 32 * 2);
    for (size_t i = 0; i < av.size(); i++) av[i] = (int)(i * 7919 % 31) - 15;
    for (size_t i = 0; i < bv.size(); i++) bv[i] = (int)(i * 104729 % 29) - 14;
    std::vector<unsigned> a(av.size() / 2), b(bv.size() / 2);
    for (size_t i = 0; i < a.size(); i++) a[i] = half(av[2 * i]) | half(av[2 * i + 1]) << 16;
    for (size_t i = 0; i < b.size(); i++) b[i] = half(bv[2 * i]) | half(bv[2 * i + 1]) << 16;
    const char *names[] = {"products, B set before the loop", "products, B set on two paths", "products, B changed in the loop"};
    for (int how = 0; how < 3; how++) {
      float *o = up(std::vector<float>(W * 32 * 4));
      products<<<W, 32>>>(up(a), up(b), o, (int)T, how);
      const auto r = down(o, W * 32 * 4);
      wrong = 0;
      for (unsigned w = 0; w < W; w++) for (unsigned lane = 0; lane < 32; lane++) for (unsigned i = 0; i < 4; i++) {
        const unsigned g = lane / 4, col = 2 * (lane % 4) + i % 2;   // row g (+ 8 for i >= 2) and column of the element
        int sum = 0;
        for (unsigned k = 0; k < T; k++) {
          const unsigned from = how == 1 ? w - w % 2 : how == 2 && k ? (w + k) % W : w;
          for (unsigned c = 0; c < 8; c++)
            sum += av[((k * 2 + i / 2) * 32 + g * 4 + c / 2) * 2 + c % 2] * bv[(from * 32 + col * 4 + c / 2) * 2 + c % 2];
        }
        wrong += !(std::fabs(r[(w * 32 + lane) * 4 + i] - (float)sum) <= 1e-4f);   // (AMD's dot product: up to 5e-5 off)
      }
      check(names[how], wrong);
    }
    // Any halves, then subnormal ones in A (a driver's own dot product may round differently, but not take them for 0)
    auto value = [](unsigned h) { return std::ldexp((double)((h & 0x3ff) + (h & 0x7c00 ? 0x400 : 0)) * (h & 0x8000 ? -1 : 1), (int)std::max(1u, h >> 10 & 31) - 25); };
    for (int small = 0; small < 2; small++) {
      unsigned seed = 5;
      auto any = [&](bool sub) { seed = seed * 1664525u + 1013904223u; return ((seed >> 9 & 0x83ff) | (sub ? 0u : (seed >> 26) % 8 + 12 << 10)); };
      for (auto &x : a) { x = any(small); x |= any(small) << 16; }
      for (auto &x : b) { x = any(false); x |= any(false) << 16; }
      float *o = up(std::vector<float>(W * 32 * 4));
      products<<<W, 32>>>(up(a), up(b), o, (int)T, 0);
      const auto r = down(o, W * 32 * 4);
      wrong = 0;
      for (unsigned w = 0; w < W; w++) for (unsigned lane = 0; lane < 32; lane++) for (unsigned i = 0; i < 4; i++) {
        const unsigned g = lane / 4, col = 2 * (lane % 4) + i % 2;
        double sum = 0, size = 0;
        for (unsigned k = 0; k < T; k++) for (unsigned c = 0; c < 8; c++) {
          const double x = value(a[(k * 2 + i / 2) * 32 + g * 4 + c / 2] >> c % 2 * 16 & 0xffff) * value(b[w * 32 + col * 4 + c / 2] >> c % 2 * 16 & 0xffff);
          sum += x, size += std::fabs(x);
        }
        wrong += !(std::fabs(r[(w * 32 + lane) * 4 + i] - sum) <= size * 0x1p-20);
      }
      check(small ? "products of subnormal halves" : "products of halves", wrong);
    }
  }
  return failed;
}
