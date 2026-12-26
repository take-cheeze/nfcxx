// The Vulkan target's own cases (tests/cuda/vulkan/run.sh). Each kernel is one that was wrong once; the host computes the
// same values and compares.
#include <cuda_runtime.h>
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
__global__ void roots(const double *in, double *out) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  out[i] = sqrt(in[i]);
}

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
  return failed;
}
