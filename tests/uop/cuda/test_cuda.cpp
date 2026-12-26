// nfcuop CUDA rendering (nfcuop_cuda.hpp): the generated kernels against the interpreter on an NVIDIA GPU. Bit for bit where the
// order of the operations is the interpreter's (contraction is off, Float32 + - * / sqrt are correctly rounded), else within a
// tolerance. What is fused and stored is checked from the programs, with or without a GPU; without one the runs are skipped.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <random>

#include "nfcuop_cuda.hpp"
#include "nfcuop_ut.hpp"
#include "ssim.hpp"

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

static Array random_ints(DType d, const Shape& shape, uint32_t seed, int lo, int hi) {
  std::mt19937 rng(seed);
  std::vector<double> v(static_cast<size_t>(numel(shape)));
  for (double& x : v) x = static_cast<int>(rng() % static_cast<uint32_t>(hi - lo + 1)) + lo;
  return Array::from_doubles(d, shape, v);
}

// Max |a - b| / max |b|; infinite when a NaN or an infinity is in one only
static double rel_err(const Array& a, const Array& b) {
  double num = 0, den = 0;
  for (size_t i = 0; i < b.data.size(); i++) {
    const double x = a.data[i].f, y = b.data[i].f;
    if (!std::isfinite(x) || !std::isfinite(y)) {
      if (std::isnan(x) != std::isnan(y) || (!std::isnan(x) && x != y)) return INFINITY;
      continue;
    }
    num = std::max(num, std::fabs(x - y));
    den = std::max(den, std::fabs(y));
  }
  return den > 0 ? num / den : num;
}

static bool same_bits(const Array& a, const Array& b) {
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
  CudaProgram program;
  std::vector<Array> ref;
  std::map<std::string, Array> feeds;
  double tol;   // 0: the interpreter's bits
};
static std::vector<Case> cases;

static const CudaProgram& add(const std::string& label, const std::vector<ut::Tensor>& roots, std::map<std::string, Array> feeds, double tol,
                              const CudaOptions& o = {}) {
  std::vector<const UOp*> r;
  std::vector<Array> ref;
  for (const auto& t : roots) r.push_back(t.uop());
  for (const UOp* u : r) ref.push_back(evaluate_array(u, feeds));
  cases.push_back({label, render_cuda(r, o), ref, std::move(feeds), tol});
  if (std::getenv("TEST_CUDA_KERNELS"))
    for (const CudaKernel& k : cases.back().program.kernels) std::printf("  %s: %s\n", label.c_str(), k.label.c_str());
  return cases.back().program;
}

static int count(const std::string& s, const std::string& what) {
  int n = 0;
  for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) n++;
  return n;
}

int main() {
  cases.reserve(64);
  {
    ut::Session s;
    auto x = s.placeholder("x", {7, 33}), y = s.placeholder("y", {33}), v = s.placeholder("v", {4, 6, 5});
    auto a = ((x * y + x / (y * y + 1.0)).sqrt() - x).sum(1, true) / 3.0;
    auto b = v.transpose({2, 0, 1}).slice(1, true, 1, true, 4).flip({0}).pad({1, 0, 2}, {0, 1, 0}).reshape({-1, 6}).max(0);
    auto c = v.swapaxes(0, 2) * 2.0 + 1.0;
    add("elementwise and movement", {a, b, c, a, x},   // an output given twice, and an input as an output
        {{"x", random_array({7, 33}, 1)}, {"y", random_array({33}, 2)}, {"v", random_array({4, 6, 5}, 3)}}, 0);
  }
  {
    ut::Session s;
    auto a = s.placeholder("a", {5, 9}, DType::Int32), b = s.placeholder("b", {5, 9}, DType::Int32);
    auto c = s.placeholder("c", {5, 9}, DType::Int8), d = s.placeholder("d", {5, 9}, DType::Int64);
    auto f = s.placeholder("f", {5, 9}, DType::Float64);
    add("integers and Float64",
        {ut::where(a < b, a * b - 7, ut::floor_divide(a, b + 100)).sum(0), (c.astype(DType::Int32) & s.scalar(255, DType::Int32)) + a,
         ut::shift_right(d * 1000003, s.scalar(3, DType::Int64)).max(1), (f * f + 1.0).sqrt().sum(0), (f * 1e9).astype(DType::Int32)},
        {{"a", random_ints(DType::Int32, {5, 9}, 4, -11, 11)}, {"b", random_ints(DType::Int32, {5, 9}, 5, -9, 9)},
         {"c", random_ints(DType::Int8, {5, 9}, 6, -128, 127)}, {"d", random_ints(DType::Int64, {5, 9}, 7, -5000, 5000)},
         {"f", Array::from_doubles(DType::Float64, {5, 9}, std::vector<double>(45, 1.2345678901234))}}, 0);
  }
  {  // functions, within a few ulps
    ut::Session s;
    auto x = s.placeholder("x", {300});
    add("functions", {x.exp(), (x * x + 0.1).log(), x.sin(), x.tanh(), x.sigmoid(), x.round(), x.floor()}, {{"x", random_array({300}, 8, 3.0)}}, 2e-6);
  }
  {  // reductions: a warp per output along the contiguous axis, NaN skipped by a max, the last block and warp not full
    ut::Session s;
    auto x = s.placeholder("x", {5, 300}), y = s.placeholder("y", {300, 37});
    Array xa = random_array({5, 300}, 9), ya = random_array({300, 37}, 10);
    xa.data[3].f = NAN;
    for (int i = 0; i < 300; i++) xa.data[static_cast<size_t>(4 * 300 + i)].f = NAN;
    ya.data[5 * 37 + 2].f = NAN;
    const CudaProgram& p = add("reductions", {x.sum(1), x.max(1), y.sum(0), y.max(0), (y * 2.0).sum()}, {{"x", xa}, {"y", ya}}, 1e-6);
    int warps = 0;
    for (const CudaKernel& k : p.kernels) warps += count(k.label, "[warp]");
    CHECK(warps == 2);
  }
  {  // rows with their reductions
    ut::Session s;
    auto x = s.placeholder("x", {2, 3, 300}), m = s.placeholder("m", {3, 300}), y = s.placeholder("y", {4, 200});
    auto rn = y / ((y * y).sum(1, true) / 200.0 + 1e-6).sqrt();
    Array xa = random_array({2, 3, 300}, 11);
    xa.data[300 + 7].f = NAN;
    const CudaProgram& p = add("rows", {(x * 0.5 + m.reshape({1, 3, 300})).softmax(2), rn},
                               {{"x", xa}, {"m", random_array({3, 300}, 12)}, {"y", random_array({4, 200}, 13)}}, 2e-6);
    CHECK(p.kernels.size() == 2 && p.temporaries == 0);
  }
  {  // fusion: values shared by elementwise outputs stay in registers; a node read at another index is another kernel's
    ut::Session s;
    auto x = s.placeholder("x", {6, 50}), y = s.placeholder("y", {6, 50});
    auto e = (x * y + 1.0) * (x - y) * (x + 2.0) * (y + 3.0) * (x + y) * (y - 4.0);   // too much to compute twice
    const CudaProgram& p = add("fusion", {e * 2.0, e - x, e * e}, {{"x", random_array({6, 50}, 14)}, {"y", random_array({6, 50}, 15)}}, 0);
    CHECK(p.kernels.size() == 1 && p.temporaries == 0);
    auto z = e * 3.0 + shifted(e, 0, 1);   // reads e at its own index and beside it: a cycle if it were e's kernel
    const CudaProgram& q = add("no cycle", {z, z + e}, {{"x", random_array({6, 50}, 14)}, {"y", random_array({6, 50}, 15)}}, 0);
    CHECK(q.kernels.size() == 1 + (count(q.kernels.back().label, "[stage") == 0) && q.temporaries <= 1);
    // e's kernel must come between: g reads f beside its index, and h reads f and g at its own
    auto f = e + 1.0, g = shifted(f, 1, 0) * e, h = f * g + g;
    add("levels", {f, g, h}, {{"x", random_array({6, 50}, 16)}, {"y", random_array({6, 50}, 17)}}, 0);
  }
  {  // a stencil under a condition reads nothing outside its buffer, and each element once
    ut::Session s;
    auto x = s.placeholder("x", {9, 11});
    auto w = window(x) + window(x * x);
    const CudaProgram& p = add("stencil", {w, shifted(shifted(x + 1.0, 2, 0), -1, 3).sum(0)}, {{"x", random_array({9, 11}, 18)}}, 0);
    const size_t k1 = p.source.find("__global__", p.source.find("__global__ void k0") + 1);
    CHECK(count(p.source.substr(0, k1), "in_0[") == 9);   // 9 x 11: a row at a time
  }
  {  // matmul (a reduction), with a tail
    ut::Session s;
    auto a = s.placeholder("a", {37, 70}), b = s.placeholder("b", {70, 45});
    add("matmul", {ut::matmul(a, b)}, {{"a", random_array({37, 70}, 19)}, {"b", random_array({70, 45}, 20)}}, 1e-5);
  }
  // Random stencils over random stencils: sizes that are not multiples of a block or a run, chained and lopsided shifts, values
  // that are not 0 outside, a stage read by one kernel or by two, outputs stored through a Permute or a Reshape
  for (uint32_t seed = 0; seed < 4; seed++) {
    ut::Session s;
    std::mt19937 rng(100 + seed);
    auto pick = [&](int lo, int hi) { return lo + static_cast<int>(rng() % static_cast<uint32_t>(hi - lo + 1)); };
    std::vector<ut::Tensor> roots;
    std::map<std::string, Array> feeds;
    int stages = 0;
    for (int k = 0; k < 6; k++) {
      const int64_t H = k == 0 ? 8 * pick(2, 9) : pick(8, 70), Wd = pick(8, 70), C = pick(1, 3);
      const std::string a = "a" + std::to_string(k), b = "b" + std::to_string(k);
      auto x = s.placeholder(a, {C, H, Wd}), y = s.placeholder(b, {C, H, Wd});
      feeds[a] = random_array({C, H, Wd}, rng());
      feeds[b] = random_array({C, H, Wd}, rng());
      auto stencil = [&](const ut::Tensor& t, int reach) {
        ut::Tensor r = t * 0.5;
        for (int i = pick(2, 5); i > 0; i--) {
          ut::Tensor u = shifted(t, pick(-reach, reach), pick(-reach, reach));
          if (pick(0, 3) == 0) u = shifted(u, pick(-1, 1), pick(-1, 1));
          if (pick(0, 3) == 0) u = shifted(u + 1.0, pick(-1, 1), pick(-1, 1));
          r = r + u * (pick(-8, 8) * 0.25);
        }
        return r;
      };
      auto e = stencil(x, 2) * stencil(y, 1) + stencil(x * y, 1), f = (stencil(y, 2) - e) * x;
      auto z = stencil(e, pick(1, 3)) + stencil(f, 1) * y;
      if (pick(0, 2) == 0) roots.push_back(stencil(f, 1).sum(0));   // f is read by two kernels: stored (a sum of at most 3 terms, in order)
      const int how = pick(0, 2);
      roots.push_back(how == 0 ? z : how == 1 ? z.transpose({2, 0, 1}) : z.reshape({C * H, Wd}));
    }
    const CudaProgram& p = add("random " + std::to_string(seed), roots, feeds, 0);
    for (const CudaKernel& k : p.kernels) stages += count(k.label, "[stage");
    CHECK(stages >= 1);
  }
  {  // the loss gradient, with fp16 images
    ut::Session s;
    SsimLoss w;
    w.l2 = 0.1f;
    w.scale = 64.0f;
    std::vector<double> img(3 * 24 * 40);
    std::mt19937 rng(21);
    for (double& v : img) v = (rng() % 1024) / 1024.0;   // an fp16 value
    CudaOptions o;
    o.half_inputs = {"image"};
    o.half_outputs = {0};
    const CudaProgram& p = add("ssim", {ssim_gradient(s, 3, 24, 40, w)},
                               {{"image", Array::from_doubles(DType::Float32, {3, 12, 40, 2}, img)}, {"target", random_ints(DType::Int8, {3, 24, 40}, 22, -128, 127)}}, 1e-3, o);
    CHECK(p.kernels.size() == 1 && p.temporaries == 0 && count(p.kernels[0].label, "[stage") == 1);
    CHECK(p.inputs[0].half == 'h' && p.outputs[0].half == 'h');
  }
  {  // refusals
    ut::Session s;
    auto x = s.placeholder("x", {4}), y = x * 2.0;
    auto refuses = [](const std::vector<const UOp*>& r, const CudaOptions& o) {
      try { render_cuda(r, o); } catch (const Error&) { return true; }
      return false;
    };
    CudaOptions in, out;
    in.half_inputs = {"nothing"};
    out.half_outputs = {0};
    CHECK(refuses({y.uop()}, in));
    CHECK(refuses({y.uop(), (y + 1.0).uop()}, out));   // read by another output
    CHECK(refuses({x.uop()}, out));
  }
  std::string why, arch;
  if (!cuda_available(&why, &arch)) {
    std::printf("SKIP test_cuda's runs: %s\ntest_cuda: %d checks, %d failed\n", why.c_str(), checks, failed);
    return failed ? 1 : 0;
  }
  // NVIDIA's shader compiler reorders some sums, NoContraction or not; the Radeon's gives the interpreter's bits
  const double slack = arch == "vulkan" ? 2e-7 : 0;
  int inexact = 0;
  // the compilers side by side, 4 at a time; the runs one after the other
  for (size_t at = 0; at < cases.size(); at += 4) {
    std::vector<std::future<std::shared_ptr<CudaModule>>> built;
    for (size_t i = at; i < std::min(cases.size(), at + 4); i++)
      built.push_back(std::async(std::launch::async, [i] { return CudaModule::compile(cases[i].program); }));
    for (size_t j = 0; j < built.size(); j++) {
      const Case& c = cases[at + j];
      checks++;
      try {
        const std::vector<Array> got = built[j].get()->run(c.feeds);
        for (size_t k = 0; k < c.ref.size(); k++) {
          const double e = is_float(c.ref[k].dtype) ? rel_err(got[k], c.ref[k]) : 0;
          if (got[k].shape == c.ref[k].shape && (c.tol > 0 && is_float(c.ref[k].dtype) ? e <= c.tol : same_bits(got[k], c.ref[k]))) continue;
          if (got[k].shape == c.ref[k].shape && is_float(c.ref[k].dtype) && e <= slack) { inexact++; continue; }
          failed++;
          std::printf("FAIL %s output %zu: rel err %.3g\n", c.label.c_str(), k, e);
        }
      } catch (const Error& e) {
        failed++;
        std::printf("FAIL %s: %s\n", c.label.c_str(), e.what());
      }
    }
  }
  if (inexact) std::printf("%d outputs differ in the last bits (at most %g)\n", inexact, slack);
  std::printf("test_cuda: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
