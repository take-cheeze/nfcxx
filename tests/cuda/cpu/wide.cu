// On a processor and a DSP: __int128 and long double in a kernel (two words and, where the compiler has no 80-bit type, a
// double: lib/cuda/cpu/nfcxx_kernel.h), and the containers on the C library's heap (std::vector, std::string,
// std::unique_ptr). The same functions run on the host. Prints "wide: 0 wrong".
#include <cuda_runtime.h>
#include <memory>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <utility>
#include <vector>

typedef __int128 s128;
typedef unsigned __int128 u128;
#define NI 16
#define NC 10

__host__ __device__ inline long fold(u128 v) { return (long)(unsigned long)(v >> 64) * 31 + (long)(unsigned long)v; }
__host__ __device__ inline long wide(int k, int i) {
  const s128 a = ((s128)(i - 100) << 70) + (s128)i * 1000003 - 17, b = (s128)(i * 7919 + 3) * ((s128)1 << 40) + 12345;
  const u128 ua = (u128)a, ub = ((u128)(unsigned long)(i + 1) * 0x9e3779b97f4a7c15ull << 11) | 5u;
  switch (k) {
    case 0: return fold((u128)(a + b)) + fold((u128)(a - b)) * 3;
    case 1: return fold((u128)(a * b)) + fold(ua * ub) * 5;
    case 2: return fold((u128)(a / b)) + fold((u128)(a % b)) * 7 + fold(ub / (u128)(i + 2)) + fold(ub % (u128)(i * 1000 + 7));
    case 3: return fold(ua / ub) + fold(ua % ub) * 3 + fold((u128)(-a / (s128)(i + 1))) + fold((u128)(a % -(s128)(i + 3)));
    case 4: return fold(ua << (i % 100)) + fold(ua >> (i % 120)) * 3 + fold((u128)(a >> (i % 127))) * 5 + fold((u128)(b << 3));
    case 5: return fold(ua & ub) + fold(ua | ub) * 3 + fold(ua ^ ub) * 5 + fold(~ua) * 7 + fold((u128)-a) * 11;
    case 6: return (a < b) + 2 * (a <= b) + 4 * (a > b) + 8 * (a == b) + 16 * (a != b) + 32 * (ua < ub) + 64 * (ua >= ub) + 128 * (a ? 1 : 0) + 256 * !(a - a);
    case 7: return (long)((double)a * 0x1p-30) + (long)((double)ua * 0x1p-80) + (long)((float)b * 0x1p-30f) + (long)((double)(u128)i * 3);
    case 8: { const s128 f = (s128)((double)i * 1e20 - 5e21); const u128 g = (u128)((float)i * 1e25f); return fold((u128)f) + fold(g) * 3 + (long)(s128)(-(double)i - 0.75); }
    case 9: { s128 s = 0; for (int j = 0; j < 40; j++) s = s * 3 + (s128)(i + j) * (j & 1 ? -1 : 1); return fold((u128)s) + (long)(s % 1000003); }
    case 10: { u128 f = 1; for (int j = 2; j <= 20 + i % 14; j++) f *= (u128)j; return fold(f) + (long)(unsigned long)(f % 1000000007u) + (long)(unsigned long)(f / ((u128)1 << 64)); }
    case 11: { const long x = (long)i * 0x123456789L - 77; const s128 w = (s128)x * x; return fold((u128)w) + (long)(w >> 64) + (long)(unsigned long)w + (long)(short)w + (int)(w >> 3); }
    // long double: values that a double holds exactly, so that a DSP's double gives the host's result
    case 12: { long double v = i; v = v * 1.5L + 0.25L; v -= (long double)(i / 2); v /= 4.0L; return (long)(v * 64.0L); }
    case 13: { const long double x = (long double)i * 0.125L - 3.0L, y = 2.5L; return (x < y) + 2 * (x <= y) + 4 * (x > y) + 8 * (x == y) + 16 * (x != -x) + 32 * (x ? 1 : 0) + 64 * (long)(x * y * 8.0L); }
    case 14: { const long double x = (long double)(float)(i * 0.5f) + (long double)(double)(i * 0.25) + (long double)(unsigned long)i + (long double)(long)-i * 2.0L;
               return (long)((double)x * 4) + (long)((float)x * 4) + (long)x + (long)(unsigned)(x < 0 ? -x : x) + (long)(short)x; }
    default: { const long double x = (long double)(((s128)(i - 100) << 70) + ((s128)i << 30)) * 0x1p-20L; const s128 back = (s128)((long double)(i - 100) * 0x1p70L); return (long)(x * 0x1p-10L) + fold((u128)back); }
  }
}

struct Count { int *n; int v; __host__ __device__ Count(int *c, int x) : n(c), v(x) { ++*n; } __host__ __device__ Count(const Count &o) : n(o.n), v(o.v) { ++*n; } __host__ __device__ ~Count() { --*n; } };
__host__ __device__ inline std::vector<int> squares(int n) { std::vector<int> v; for (int j = 0; j < n; j++) v.push_back(j * j); return v; }
__host__ __device__ inline long cont(int k, int i) {
  switch (k) {
    case 0: { std::vector<int> v; for (int j = 0; j < 40 + i % 9; j++) v.push_back(i + j); v.pop_back(); long s = (long)v.size() * 1000 + v.front() + v.back() + v[7];
              for (int x : v) s += x; return s + (v.capacity() >= v.size()) + v.empty(); }
    case 1: { std::vector<double> v(5, 1.5); v.resize(9); v.resize(12, 2.0); v[3] = i; v.insert(v.begin() + 2, 7.0); v.erase(v.begin()); v.erase(v.begin() + 4, v.begin() + 6);
              double s = 0; for (unsigned long j = 0; j < v.size(); j++) s = s * 2 + v[j]; return (long)s + (long)v.size(); }
    case 2: { std::vector<int> v{3, 1, 4, 1, 5, i}, w(v), z; z = v; z.push_back(9); std::vector<int> m(std::move(w)); m[0] = 100; v.swap(z); v.reserve(64);
              return v.size() * 10000 + z.size() * 1000 + m.size() * 100 + w.size() * 10 + (v == z) + 2 * (m != z) + v.back() + z.back() + m[0] + (long)(v.data() == &v[0]); }
    case 3: { int live = 0; long s = 0; { std::vector<Count> v; for (int j = 0; j < 9 + i % 5; j++) v.emplace_back(&live, j); s = live; v.pop_back(); v.erase(v.begin() + 1); s = s * 100 + live;
              std::vector<Count> c(v); s = s * 100 + live; v.clear(); s = s * 100 + live + c[1].v; } return s * 10 + live; }
    case 4: { std::vector<std::vector<int>> g; for (int j = 0; j < 4; j++) g.push_back(squares(j + i % 6 + 1)); long s = 0; for (const auto &r : g) s = s * 7 + (long)r.size() + r.back(); return s + squares(i % 20 + 1).back(); }
    case 5: { std::string a("kernel"), b = a + "-" + std::to_string(i - 100); b += '!'; b += a; std::string c(b.substr(3, 5)); c.push_back('x');
              return (long)b.size() * 1000 + b.find('-') * 100 + (long)b.find("!k") + b[8] + c.back() + (long)c.size() + (a == "kernel") + 2 * (a != b) + 4 * (a < b) + (b.compare(a) > 0) * 16 + (a.compare(b) < 0) * 32; }
    case 6: { std::string s; for (int j = 0; j < 30 + i % 40; j++) s += (char)('a' + (i + j) % 26); std::string t(s); t.pop_back(); s = t; s.append("zz"); const char *p = s.c_str(); long h = 0;
              for (unsigned long j = 0; p[j]; j++) h = h * 31 + p[j]; return h + (long)s.length() + (s.find('q') == std::string::npos) + (long)std::string(3, 'k').size() + s.empty(); }
    case 7: { int live = 0; long s = 0; { std::unique_ptr<Count> p = std::make_unique<Count>(&live, i), q; s = live + (p ? 10 : 0) + (q ? 100 : 0); q = std::move(p); s = s * 10 + live + (p ? 1 : 0) + q->v + (*q).v;
              q.reset(new Count(&live, 5)); s = s * 10 + live + q.get()->v; Count *raw = q.release(); s += live; delete raw; } return s * 10 + live; }
    case 8: { std::vector<std::string> names; for (int j = 0; j < 5; j++) names.push_back(std::to_string(i * j) + "_" + std::to_string(j)); long s = 0; for (const std::string &n : names) s = s * 3 + (long)n.size() + n[0];
              names.erase(names.begin() + 2); return s + (long)names.size() + names.back().back(); }
    default: { std::vector<std::unique_ptr<int>> v; for (int j = 0; j < 6; j++) v.push_back(std::make_unique<int>(i + j)); long s = 0; for (const auto &p : v) s += *p; std::unique_ptr<int> t = std::move(v[2]); return s + *t + (v[2] ? 1000 : 0); }
  }
}

__global__ void k(long *p, int n) {
  const int i = blockIdx.x * blockDim.x + threadIdx.x;
  if (i >= n) return;
  for (int v = 0; v < NI; v++) p[v * n + i] = wide(v, i);
  for (int v = 0; v < NC; v++) p[(NI + v) * n + i] = cont(v, i);
}

int main() {
  const int n = 200;
  const size_t bytes = (NI + NC) * n * sizeof(long);
  long *d, *h = (long *)malloc(bytes);
  cudaMalloc(&d, bytes);
  k<<<(n + 63) / 64, 64>>>(d, n);
  cudaMemcpy(h, d, bytes, cudaMemcpyDeviceToHost);
  int wrong = 0;
  for (int v = 0; v < NI + NC; v++)
    for (int i = 0; i < n; i++) {
      const long want = v < NI ? wide(v, i) : cont(v - NI, i);
      if (h[v * n + i] != want) { if (wrong++ < 12) printf("wrong: %s %d at %d: %ld, expected %ld\n", v < NI ? "wide" : "container", v < NI ? v : v - NI, i, h[v * n + i], want); }
    }
  printf("wide: %d wrong\n", wrong);
  return wrong != 0;
}
