// SYCL prototype of OpenFOAM's offloaded loops (docs/notes/openfoam.md): for_each and transform_reduce as kernels, on
// the LDU matrix layout (owner/neighbour faces, upper/lower coefficients) with Amul's arithmetic in double, inside a
// diagonally preconditioned conjugate gradient. Amul is checked against OpenFOAM's serial face loop.
//   scripts/sycl-build.rb --cpu ldu_cg.cpp -o ldu_cpu && ./ldu_cpu
//   scripts/sycl-build.rb --backend=vulkan ldu_cg.cpp -o ldu_vk && ./ldu_vk
// -D REFS runs a functor that holds references to host objects, as OpenFOAM's functors do. It passes on the CPU and on
// lavapipe, where host and device addresses are the same, and is expected to fail on a GPU without unified memory.
#include <sycl/sycl.hpp>
#include <cstdio>
#include <cmath>
#include <vector>
using label = int; using scalar = double;
static sycl::queue *Q;
template <class T> T *dev(size_t n) { return sycl::malloc_shared<T>(n, *Q); }
template <class F> void for_each_n(label n, F f) { Q->parallel_for(sycl::range<1>(n), [=](sycl::id<1> i) { f(label(i[0])); }).wait(); }
constexpr label CH = 256;
template <class F> scalar transform_reduce(label n, scalar *part, F f) {   // fixed chunks: the same bits on every device
  label nc = (n + CH - 1) / CH;
  for_each_n(nc, [=](label c) { scalar s = 0; label e = (c + 1) * CH; if (e > n) e = n; for (label i = c * CH; i < e; ++i) s += f(i); part[c] = s; });
  scalar s = 0; for (label c = 0; c < nc; ++c) s += part[c]; return s;
}
#ifdef REFS
struct UList { label size_; scalar *v_; scalar &operator[](label i) const { return v_[i]; } };
struct RefFunctor { const UList &x; const UList &y; void operator()(label i) const { y[i] = 2 * x[i]; } };
#endif
int main(int argc, char **argv) {
  sycl::queue q; Q = &q;
  const label N = argc > 1 ? atoi(argv[1]) : 24, nC = N * N * N;
  std::vector<label> l, u;                       // upper-triangular face order, as OpenFOAM's
  for (label c = 0; c < nC; ++c) { label i = c % N, j = c / N % N, k = c / (N * N);
    if (i + 1 < N) { l.push_back(c); u.push_back(c + 1); } if (j + 1 < N) { l.push_back(c); u.push_back(c + N); }
    if (k + 1 < N) { l.push_back(c); u.push_back(c + N * N); } }
  const label nF = l.size();
  label *own = dev<label>(nF), *nei = dev<label>(nF), *os = dev<label>(nC + 1), *ls = dev<label>(nC + 1), *lo = dev<label>(nF);
  scalar *up = dev<scalar>(nF), *lw = dev<scalar>(nF), *dg = dev<scalar>(nC), *x = dev<scalar>(nC), *b = dev<scalar>(nC),
         *r = dev<scalar>(nC), *z = dev<scalar>(nC), *p = dev<scalar>(nC), *Ap = dev<scalar>(nC), *part = dev<scalar>(nC / CH + 1);
  for (label c = 0; c <= nC; ++c) os[c] = ls[c] = 0;
  for (label c = 0; c < nC; ++c) { dg[c] = 0.01; x[c] = 0; b[c] = sin(0.37 * c) + 0.1; }
  for (label f = 0; f < nF; ++f) { own[f] = l[f]; nei[f] = u[f]; up[f] = lw[f] = -(1 + 0.3 * sin(f)); dg[l[f]] -= up[f]; dg[u[f]] -= up[f]; os[l[f] + 1]++; ls[u[f] + 1]++; }
  for (label c = 0; c < nC; ++c) { os[c + 1] += os[c]; ls[c + 1] += ls[c]; }
  { std::vector<label> n(ls, ls + nC); for (label f = 0; f < nF; ++f) lo[n[u[f]]++] = f; }
#ifdef REFS
  { UList X{nC, b}, Y{nC, z}; for_each_n(nC, RefFunctor{X, Y}); label bad = 0; for (label c = 0; c < nC; ++c) bad += z[c] != 2 * b[c]; printf("refs: %d wrong\n", bad); return bad != 0; }
#endif
  auto Amul = [=](label c) { scalar s = dg[c] * p[c];
    for (label f = os[c]; f < os[c + 1]; ++f) s += up[f] * p[nei[f]];
    for (label k = ls[c]; k < ls[c + 1]; ++k) { label f = lo[k]; s += lw[f] * p[own[f]]; } Ap[c] = s; };
  for_each_n(nC, [=](label c) { r[c] = b[c]; p[c] = z[c] = r[c] / dg[c]; });
  for_each_n(nC, Amul);                          // against OpenFOAM's serial face loop
  { std::vector<scalar> h(nC); for (label c = 0; c < nC; ++c) h[c] = dg[c] * p[c];
    for (label f = 0; f < nF; ++f) { h[u[f]] += lw[f] * p[l[f]]; h[l[f]] += up[f] * p[u[f]]; }
    scalar m = 0; for (label c = 0; c < nC; ++c) m = fmax(m, fabs(h[c] - Ap[c]) / (1 + fabs(h[c]))); printf("Amul vs face loop: max rel diff %.2e\n", m); if (m > 1e-13) return 2; }
  scalar rz = transform_reduce(nC, part, [=](label c) { return r[c] * z[c]; }), rr0 = transform_reduce(nC, part, [=](label c) { return r[c] * r[c]; }), rr = rr0;
  int it = 0;
  for (; it < 500 && rr > 1e-20 * rr0; ++it) {
    for_each_n(nC, Amul);
    scalar a = rz / transform_reduce(nC, part, [=](label c) { return p[c] * Ap[c]; });
    for_each_n(nC, [=](label c) { x[c] += a * p[c]; r[c] -= a * Ap[c]; z[c] = r[c] / dg[c]; });
    scalar n = transform_reduce(nC, part, [=](label c) { return r[c] * z[c]; }), be = n / rz; rz = n;
    rr = transform_reduce(nC, part, [=](label c) { return r[c] * r[c]; });
    for_each_n(nC, [=](label c) { p[c] = z[c] + be * p[c]; });
  }
  scalar t = 0; { std::vector<scalar> h(nC); for (label c = 0; c < nC; ++c) h[c] = dg[c] * x[c] - b[c];
    for (label f = 0; f < nF; ++f) { h[u[f]] += lw[f] * x[l[f]]; h[l[f]] += up[f] * x[u[f]]; } for (scalar v : h) t += v * v; }
  printf("cells %d faces %d iters %d true residual %.3e\n", nC, nF, it, sqrt(t / rr0)); return t / rr0 > 1e-18;
}
