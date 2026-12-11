// nfcuop OpenCL rendering (nfcuop_opencl.hpp): the generated kernels against the interpreter on an OpenCL GPU.
//   - without XMX: elementwise chains, reductions, movement ops, softmax and dtypes, bit for bit (Float32 + - * / sqrt are
//     correctly rounded and contraction is off; exp2/log2/sin are OpenCL's float functions, compared within a few ulps)
//   - with XMX (when the device has 16-lane DPAS with tf32): which reductions become DPAS kernels, and their values within
//     tf32's error, on edge sizes (tails in M, N and K), transposed operands, batches and a fused producer
// Prints SKIP when no OpenCL GPU can be opened (NFCUOP_OPENCL_* select it, nfcuop_opencl.hpp).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "nfcuop_opencl.hpp"
#include "nfcuop_ut.hpp"

using namespace nfcuop;

static int checks = 0, failed = 0;
#define CHECK(cond)                                                                        \
  do {                                                                                     \
    checks++;                                                                              \
    if (!(cond)) { failed++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
  } while (0)

static Array random_array(const Shape& shape, uint32_t seed, double scale = 1.0) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> nd(0.0, scale);
  std::vector<double> v(static_cast<size_t>(numel(shape)));
  for (double& x : v) x = static_cast<float>(nd(rng));
  return Array::from_doubles(DType::Float32, shape, v);
}

// Max |a - b| / max |b| over the elements (NaN on either side must be NaN on both).
static double rel_err(const Array& a, const Array& b) {
  double num = 0, den = 0;
  for (size_t i = 0; i < b.data.size(); i++) {
    const double x = a.data[i].f, y = b.data[i].f;
    if (std::isnan(x) || std::isnan(y)) {
      if (std::isnan(x) != std::isnan(y)) return INFINITY;
      continue;
    }
    num = std::max(num, std::fabs(x - y));
    den = std::max(den, std::fabs(y));
  }
  return den > 0 ? num / den : num;
}

static bool same_bits(const Array& a, const Array& b) {
  if (a.dtype != b.dtype || a.shape != b.shape) return false;
  for (size_t i = 0; i < a.data.size(); i++) {
    if (is_float(a.dtype)) {
      const double x = a.data[i].f, y = b.data[i].f;
      if (std::isnan(x) && std::isnan(y)) continue;
      if (x != y || std::signbit(x) != std::signbit(y)) return false;
    } else if (a.data[i].i != b.data[i].i) {
      return false;
    }
  }
  return true;
}

struct Case {
  std::string label;
  std::vector<const UOp*> roots;
  std::map<std::string, Array> feeds;
};

// Runs a case with and without XMX; returns the XMX program's kernel count on XMX.
static int run_case(const Case& c, bool dpas, bool exact, double tol_xmx, int want_xmx = -1) {
  std::vector<Array> ref;
  for (const UOp* r : c.roots) ref.push_back(evaluate_array(r, c.feeds));
  // without XMX, then XMX with each operand precision (a 16-bit product's error: about 2^-8 (bf16) or 2^-11 (fp16) per
  // operand, relative to the largest output)
  const struct { bool xmx; MatmulPrecision prec; double tol; const char* name; } runs[] = {
      {false, MatmulPrecision::TF32, 0, "fp32"}, {true, MatmulPrecision::TF32, tol_xmx, "tf32"},
      {true, MatmulPrecision::BF16, 2e-2, "bf16"}, {true, MatmulPrecision::FP16, 4e-3, "fp16"}};
  int xmx_kernels = 0;
  for (const auto& run : runs) {
    const bool xmx = run.xmx;
    if (xmx && !dpas) continue;
    OpenCLOptions o;
    o.xmx = xmx;
    o.matmul = run.prec;
    OpenCLProgram p = render_opencl(c.roots, o);
    if (std::getenv("TEST_OPENCL_KERNELS"))   // the kernels of each case, to see which paths it takes
      for (const OpenCLKernel& k : p.kernels) std::printf("  %s %s: %s\n", c.label.c_str(), run.name, k.label.c_str());
    std::vector<Array> got;
    try {
      got = OpenCLModule::build(p)->run(c.feeds);
    } catch (const Error& e) {
      failed++;
      std::printf("FAIL %s (%s): %s\n", c.label.c_str(), run.name, e.what());
      return 0;
    }
    for (size_t k = 0; k < ref.size(); k++) {
      const bool xmx_here = xmx && p.xmx_kernels > 0;
      const bool ok = (exact && !xmx_here) ? same_bits(got[k], ref[k]) : rel_err(got[k], ref[k]) <= (xmx_here ? run.tol : 1e-6);
      checks++;
      if (!ok) {
        failed++;
        std::printf("FAIL %s (%s) output %zu: rel err %.3g\n", c.label.c_str(), run.name, k, rel_err(got[k], ref[k]));
      }
    }
    if (xmx) {
      if (want_xmx >= 0) {
        checks++;
        if (p.xmx_kernels != want_xmx) {
          failed++;
          std::printf("FAIL %s: %d XMX kernel(s), expected %d\n", c.label.c_str(), p.xmx_kernels, want_xmx);
        }
      }
      xmx_kernels = p.xmx_kernels;
    } else {
      checks++;
      if (p.xmx_kernels != 0) {
        failed++;
        std::printf("FAIL %s: XMX kernels with xmx off\n", c.label.c_str());
      }
    }
  }
  return xmx_kernels;
}

int main() {
  std::string why;
  bool dpas = false;
  if (!opencl_available(&why, &dpas)) {
    std::printf("SKIP test_opencl: %s\n", why.c_str());
    return 0;
  }
  std::printf("test_opencl: DPAS %s\n", dpas ? "yes" : "no (the XMX cases are skipped)");
  const double tf32 = 4e-3;   // tf32 operands: a 10-bit mantissa

  {  // elementwise, broadcasting and a reduction, exact
    ut::Session s;
    auto x = s.placeholder("x", {7, 33});
    auto y = s.placeholder("y", {33});
    auto z = ((x * y + x / (y * y + 1.0)).sqrt() - x).sum(1, true) / 3.0;
    run_case({"elementwise+sum", {z.uop()}, {{"x", random_array({7, 33}, 1)}, {"y", random_array({33}, 2)}}}, dpas, true, tf32, 0);
  }
  {  // movement ops: transpose, slice, flip, pad, reshape
    ut::Session s;
    auto x = s.placeholder("x", {4, 6, 5});
    auto t = x.transpose({2, 0, 1}).slice(1, true, 1, true, 4).flip({0}).pad({1, 0, 2}, {0, 1, 0}).reshape({-1, 6}).max(0);
    run_case({"movement+max", {t.uop()}, {{"x", random_array({4, 6, 5}, 3)}}}, dpas, true, tf32, 0);
  }
  {  // transposes stored in 16-wide strips ([t16]): tails on both axes, a batch, a fused producer, axes between them
    ut::Session s;
    auto x = s.placeholder("x", {37, 50});
    auto y = s.placeholder("y", {3, 20, 33});
    auto z = s.placeholder("z", {2, 17, 3, 40});
    run_case({"transposes", {x.transpose({1, 0}).uop(), (y * 2.0 + 1.0).swapaxes(1, 2).uop(), z.transpose({0, 3, 2, 1}).uop()},
              {{"x", random_array({37, 50}, 20)}, {"y", random_array({3, 20, 33}, 21)}, {"z", random_array({2, 17, 3, 40}, 22)}}},
             dpas, true, tf32, 0);
  }
  {  // softmax and RMSNorm-like rows, several outputs
    ut::Session s;
    auto x = s.placeholder("x", {12, 40});
    auto sm = x.softmax(1);
    auto rn = x / ((x * x).sum(1, true) / 40.0 + 1e-6).sqrt();
    run_case({"softmax+norm", {sm.uop(), rn.uop()}, {{"x", random_array({12, 40}, 4)}}}, dpas, false, tf32, 0);
  }
  {  // rows fused with their reductions ([row]): a masked softmax (a NaN in one row), an RMSNorm, and a softmax whose max is
     // also an output (stored by its own kernel; the sum is fused)
    ut::Session s;
    auto x = s.placeholder("x", {2, 3, 300});
    auto m = s.placeholder("m", {3, 300});
    auto y = s.placeholder("y", {4, 200});
    auto sm = (x * 0.5 + m.reshape({1, 3, 300})).softmax(2);
    auto rn = y / ((y * y).sum(1, true) / 200.0 + 1e-6).sqrt();
    auto ym = y.max(1, true);
    auto sm2 = (y - ym).exp() / (y - ym).exp().sum(1, true);
    Array xa = random_array({2, 3, 300}, 30);
    xa.data[300 + 7].f = NAN;
    run_case({"row fusion", {sm.uop(), rn.uop(), sm2.uop(), ym.uop()}, {{"x", xa}, {"m", random_array({3, 300}, 31)}, {"y", random_array({4, 200}, 32)}}},
             dpas, false, tf32, 0);
  }
  {  // column reductions ([col]): 16 outputs per sub-group along the last axis, a tail of 37, a NaN and an all-NaN column, 3-D
    ut::Session s;
    auto y = s.placeholder("y", {300, 37});
    auto z = s.placeholder("z", {3, 100, 20});
    Array ya = random_array({300, 37}, 33);
    ya.data[5 * 37 + 2].f = NAN;                                   // column 2: one NaN (the max skips it)
    for (int i = 0; i < 300; i++) ya.data[i * 37 + 36].f = NAN;   // column 36: all NaN
    run_case({"column sum/max", {y.sum(0).uop(), y.max(0).uop(), (z * 2.0).sum(1, true).uop()}, {{"y", ya}, {"z", random_array({3, 100, 20}, 34)}}},
             dpas, false, tf32, 0);
  }
  {  // int32 and bool
    ut::Session s;
    auto a = s.placeholder("a", {5, 9}, DType::Int32);
    auto b = s.placeholder("b", {5, 9}, DType::Int32);
    auto r = ut::where(a < b, a * b - 7, ut::floor_divide(a, b + 100)).sum(0);
    std::vector<double> va, vb;
    for (int i = 0; i < 45; i++) { va.push_back((i * 37) % 23 - 11); vb.push_back((i * 11) % 19 - 9); }
    run_case({"int32", {r.uop()}, {{"a", Array::from_doubles(DType::Int32, {5, 9}, va)}, {"b", Array::from_doubles(DType::Int32, {5, 9}, vb)}}},
             dpas, true, tf32, 0);
  }
  {  // long reductions (a sub-group per output): along the contiguous axis and across rows, a max over NaN (skipped) and all-NaN
    ut::Session s;
    auto x = s.placeholder("x", {5, 300});
    auto y = s.placeholder("y", {300, 7});
    Array xa = random_array({5, 300}, 5);
    xa.data[3].f = NAN;   // row 0: one NaN, skipped by the max
    for (int i = 0; i < 300; i++) xa.data[4 * 300 + i].f = NAN;   // row 4: all NaN
    run_case({"long sum/max", {x.sum(1).uop(), x.max(1).uop(), y.sum(0).uop(), y.max(0).uop()}, {{"x", xa}, {"y", random_array({300, 7}, 6)}}},
             dpas, false, tf32, 0);
  }
  {  // grouped-query attention scores: 3 query heads over each of 2 key heads (the key broadcast along the group axis)
    ut::Session s;
    auto q = s.placeholder("q", {2, 3, 40, 32});
    auto k = s.placeholder("k", {2, 1, 48, 32});
    auto y = ut::matmul(q, k.broadcast_to({2, 3, 48, 32}).swapaxes(2, 3));
    run_case({"mm grouped heads", {y.uop()}, {{"q", random_array({2, 3, 40, 32}, 7)}, {"k", random_array({2, 1, 48, 32}, 8)}}}, dpas, false, tf32, 1);
  }
  // matmuls: aligned, tails in M, N and K, a transposed B (x @ w^T), a transposed A, both stored transposed first (M or N from
  // 256), a batch, a fused producer (the norm is stored and read at strides), and products too thin for a DPAS tile
  struct MM { const char* label; int64_t b, m, k, n; bool ta, tb, norm; int want; };
  const MM mms[] = {
      {"mm 64x96x128", 1, 64, 96, 128, false, false, false, 1},
      {"mm tails 37x45x50", 1, 37, 45, 50, false, false, false, 1},
      {"mm x@w^T", 1, 48, 64, 80, false, true, false, 1},
      {"mm a^T@b", 1, 40, 24, 33, true, false, false, 1},
      {"mm x@w^T stored w^T", 1, 300, 40, 50, false, true, false, 1},
      {"mm a^T@b stored a^T", 1, 24, 40, 260, true, false, false, 1},
      {"mm batch 2x3", 6, 20, 24, 36, false, true, false, 1},
      {"mm norm->proj", 1, 32, 64, 96, false, true, true, 1},
      {"mm thin M=6 (decode attention: query heads per KV head)", 12, 6, 128, 256, false, true, false, 1},
      {"mm thin M=4", 1, 4, 32, 64, false, false, false, 1},
      {"mm thin M=2", 1, 2, 32, 64, false, false, false, 0},
      {"mm thin K=4", 1, 32, 4, 64, false, false, false, 0},
  };
  for (const MM& c : mms) {
    ut::Session s;
    const Shape sa = c.ta ? Shape{c.k, c.m} : Shape{c.m, c.k}, sb = c.tb ? Shape{c.n, c.k} : Shape{c.k, c.n};
    Shape fa = sa, fb = sb;
    if (c.b > 1) { fa.insert(fa.begin(), {2, c.b / 2}); fb.insert(fb.begin(), {2, c.b / 2}); }
    auto a = s.placeholder("a", fa);
    auto b = s.placeholder("b", fb);
    const int64_t r = static_cast<int64_t>(fa.size());
    auto A = c.ta ? a.swapaxes(r - 1, r - 2) : a;
    auto B = c.tb ? b.swapaxes(r - 1, r - 2) : b;
    if (c.norm) A = A / ((A * A).sum(r - 1, true) / static_cast<double>(c.k) + 1e-6).sqrt();
    auto y = ut::matmul(A, B);
    run_case({c.label, {y.uop()}, {{"a", random_array(fa, 10)}, {"b", random_array(fb, 11)}}}, dpas, false, tf32, c.want);
  }
  // nodes stored in 16 bits ([h], 16-bit products only): a product's result that only a product reads (C, then A), an
  // elementwise B (the VNNI read), a stored w^T ([t16] with 16-bit stores), and tails in M, N and K
  struct H { const char* label; int64_t m, k, n, p; };
  const H hs[] = {{"16-bit chain 64x64x96x48", 64, 64, 96, 48}, {"16-bit chain tails 37x72x40x56", 37, 72, 40, 56}};
  for (const H& c : hs) {
    ut::Session s;
    auto a = s.placeholder("a", {c.m, c.k});
    auto b = s.placeholder("b", {c.k, c.n});
    auto w = s.placeholder("w", {c.p, c.n});
    auto y = ut::matmul(ut::matmul(a, b * 0.5), w.transpose({1, 0}));
    auto z = ut::matmul(s.placeholder("x", {256, c.n}), w.transpose({1, 0}));
    run_case({c.label, {y.uop(), z.uop()},
              {{"a", random_array({c.m, c.k}, 30)}, {"b", random_array({c.k, c.n}, 31)}, {"w", random_array({c.p, c.n}, 32)},
               {"x", random_array({256, c.n}, 33)}}},
             dpas, false, tf32, 3);
  }
  {  // softmax rows of 2048 and 1040: the row value read by every pass stays in registers (2048 / 16 a lane, 256 registers)
    ut::Session s;
    for (int64_t L : {2048, 1040}) {
      auto x = s.placeholder("x" + std::to_string(L), {6, L});
      run_case({"softmax rows of " + std::to_string(L), {(x * 3.0).softmax(1).uop()}, {{"x" + std::to_string(L), random_array({6, L}, 60)}}},
               dpas, false, tf32);
    }
  }
  {  // 16-bit A contiguous along M (a^T @ b): one operand only products read (stored in 16 bits), one also read by an
     // elementwise output (a 16-bit copy beside it), M with a tail
    ut::Session s;
    auto x = s.placeholder("x", {96, 264});
    auto x2 = s.placeholder("x2", {96, 264});
    auto b = s.placeholder("b", {96, 48});
    auto t = x * 2.0;
    auto u = x2 * 3.0 - 1.0;
    auto y1 = ut::matmul(t.transpose({1, 0}), b);
    auto y2 = ut::matmul(u.transpose({1, 0}), b);
    run_case({"16-bit A^T", {y1.uop(), y2.uop(), (t + 1.0).uop()},
              {{"x", random_array({96, 264}, 50)}, {"x2", random_array({96, 264}, 51)}, {"b", random_array({96, 48}, 52)}}},
             dpas, false, tf32, 2);
  }
  {  // attention (flash_ with 16-bit products): Q K^T scaled, a mask with -inf, softmax, @ V; two heads, 256 queries and keys
    ut::Session s;
    const int64_t T = 256, D = 32;
    auto q = s.placeholder("q", {1, 2, T, D});
    auto kk = s.placeholder("k", {1, 2, T, D});
    auto v = s.placeholder("v", {1, 2, T, D});
    auto mask = s.placeholder("mask", {T, T});
    auto sc = ut::matmul(q, kk.transpose({0, 1, 3, 2})) * (1.0 / std::sqrt(static_cast<double>(D))) + mask.reshape({1, 1, T, T});
    auto o = ut::matmul(sc.softmax(3), v);
    std::vector<double> mv;
    for (int64_t i = 0; i < T; i++)
      for (int64_t j = 0; j < T; j++) mv.push_back(j <= i ? 0.0 : -INFINITY);   // causal
    Case c{"attention", {o.uop()}, {{"q", random_array({1, 2, T, D}, 40)}, {"k", random_array({1, 2, T, D}, 41)}, {"v", random_array({1, 2, T, D}, 42)},
                                    {"mask", Array::from_doubles(DType::Float32, {T, T}, mv)}}};
    run_case(c, dpas, false, tf32);
    if (dpas)
      for (MatmulPrecision prec : {MatmulPrecision::FP16, MatmulPrecision::BF16}) {
        OpenCLOptions oo;
        oo.xmx = true;
        oo.matmul = prec;
        int flash = 0;
        for (const OpenCLKernel& k : render_opencl(c.roots, oo).kernels) flash += k.label.rfind("flash", 0) == 0 ? 1 : 0;
        checks++;
        if (flash != 1) {
          failed++;
          std::printf("FAIL attention: %d flash kernel(s), expected 1\n", flash);
        }
      }
  }
  std::printf("test_opencl: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
