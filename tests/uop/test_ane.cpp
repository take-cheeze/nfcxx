// ANEModule (nfcuop_ane.hpp, experimental): the Float32 cases of device_cases.hpp, all of each on the Neural Engine, against the
// interpreter; the functions CoreMLOptions::ane composes, over their domains; the ANE's own answers for ties, NaN and infinity; split products; and modules built again and again.
// SKIP without the private framework or without an ANE.
//   test_ane bench    also times a matmul with constant weights against CoreMLModule
#include <cstdio>
#include <cstring>

#include "device_cases.hpp"
#include "nfcuop_ane.hpp"
#include "nfcuop_raw.hpp"

using namespace nfcuop;
using namespace device_cases;

static int checks = 0, failed = 0;
static void check(bool ok, const std::string& what) {
  checks++;
  if (!ok) { failed++; std::printf("FAIL %s\n", what.c_str()); }
}

static CoreMLOptions for_ane() {
  CoreMLOptions o;
  o.ane = true;
  return o;
}

// Integers are refused.
static bool has_ints(const Case& c) {
  for (const UOp* r : c.roots)
    for (const UOp* u : toposort(r))
      if (u->dtype == DType::Int32) return true;
  return false;
}

int main(int argc, char** argv) {
  std::string why;
  if (!ane_available(&why)) {
    std::printf("SKIP test_ane: %s\n", why.c_str());
    return 0;
  }
  Graph g;
  std::deque<ut::Session> ss;
  std::vector<Case> cs = op_cases(g);
  for (Case& c : net_cases(ss)) cs.push_back(c);
  for (const Case& c : cs) {
    if (c.label == "round" || c.label == "max nan" || c.label == "mul inf" || c.label == "elementwise and max" || c.label == "cmplt nan" || c.label == "cmpne nan" || has_ints(c)) continue;
    CoreMLProgram p;
    try {
      p = render_coreml(c.roots, for_ane());
    } catch (const Error& e) {
      check(c.label.compare(0, 2, "i8") == 0 || c.label.compare(0, 3, "i64") == 0, c.label + ": " + e.what());
      continue;
    }
    try {
      const std::vector<Array> got = ANEModule::build(p)->run(c.feeds);
      for (size_t k = 0; k < got.size(); k++) {
        const Array ref = evaluate_array(c.roots[k], c.feeds);
        const double err = rel_err(got[k], ref);
        check(got[k].dtype == ref.dtype && got[k].shape == ref.shape && err <= 3e-3, c.label + " output " + std::to_string(k) + ": relative error " + std::to_string(err));
      }
    } catch (const Error& e) {
      check(false, c.label + ": " + e.what());
    }
  }
  // The composed functions, 4096 points each: the error against the interpreter on the Float16 inputs, relative where |f| > 1
  const struct { const char* name; Op op; double from, to, tol; } sweeps[] = {
      {"tan", Op::Tan, -1.4, 1.4, 6e-3},   {"asin", Op::Asin, -1, 1, 3e-3},      {"acos", Op::Acos, -1, 1, 3e-3},   {"atan", Op::Atan, -20, 20, 3e-3},
      {"sinh", Op::Sinh, -11, 11, 6e-3},   {"cosh", Op::Cosh, -11, 11, 6e-3},    {"asinh", Op::Asinh, -300, 300, 3e-3}, {"asinh near 0", Op::Asinh, -2, 2, 3e-3},
      {"acosh", Op::Acosh, 1, 4, 3e-3},    {"acosh far", Op::Acosh, 1, 3e4, 3e-3}, {"atanh", Op::Atanh, -0.99, 0.99, 6e-3}, {"expm1", Op::Expm1, -10, 10, 6e-3},
      {"expm1 near 0", Op::Expm1, -.9, .9, 3e-3}, {"log1p", Op::Log1p, -0.9, 6e4, 3e-3}, {"cosh far", Op::Cosh, 11, 11.7, 1e-2}, {"log1p near 0", Op::Log1p, -.9, 1, 3e-3}};
  for (const auto& w : sweeps) {
    std::vector<double> v;
    for (int i = 0; i < 4096; i++) v.push_back(float_of_half(half_of(static_cast<float>(w.from + (w.to - w.from) * i / 4095))));
    const std::map<std::string, Array> f{{"s", Array::from_doubles(DType::Float32, {4096}, v)}};
    const UOp* u = g.alu(w.op, {g.var("s", DType::Float32, {4096})});
    try {
      const Array got = ANEModule::build(render_coreml({u}, for_ane()))->run(f)[0], ref = evaluate_array(u, f);
      double worst = 0, at = 0;
      for (size_t k = 0; k < v.size(); k++) {
        const double e = std::fabs(got.data[k].f - ref.data[k].f) / std::max(1.0, std::fabs(ref.data[k].f));
        if (!(e <= worst)) { worst = e; at = v[k]; }
      }
      check(worst <= w.tol, std::string(w.name) + ": error " + std::to_string(worst) + " at " + std::to_string(at));
      if (argc > 1) std::printf("%-13s error %.2g at %g\n", w.name, worst, at);
    } catch (const Error& e) {
      check(false, std::string(w.name) + ": " + e.what());
    }
  }
  // Products that are split, against the same sums in double
  const struct { int64_t m, k, n; bool flip; int matmuls; } splits[] = {{2, 4096, 2048, false, 2}, {2, 2048, 4096, true, 2}, {128, 8192, 128, false, 2}, {3, 8200, 1024, true, 3}, {2, 8192, 8192, false, 4}};
  for (const auto& c : splits) {
    ut::Session s;
    CoreMLOptions o = for_ane();
    const Array x = random_array({c.m, c.k}, 1), w = random_array(c.flip ? Shape{c.n, c.k} : Shape{c.k, c.n}, 2, .05);
    o.weights["w"] = w;
    const std::string label = "split " + std::to_string(c.m) + "x" + std::to_string(c.k) + "x" + std::to_string(c.n);
    const auto W = s.placeholder("w", w.shape);
    try {
      const CoreMLProgram p = render_coreml({ut::matmul(s.placeholder("x", x.shape), c.flip ? W.swapaxes(0, 1) : W).uop()}, o);
      check(p.matmuls == c.matmuls, label + ": " + std::to_string(p.matmuls) + " products");
      const Array got = ANEModule::build(p)->run({{"x", x}})[0];
      Array ref = got;
      for (int64_t i = 0; i < c.m; i++)
        for (int64_t j = 0; j < c.n; j++) {
          double t = 0;
          for (int64_t l = 0; l < c.k; l++) t += x.data[static_cast<size_t>(i * c.k + l)].f * w.data[static_cast<size_t>(c.flip ? j * c.k + l : l * c.n + j)].f;
          ref.data[static_cast<size_t>(i * c.n + j)].f = t;
        }
      check(rel_err(got, ref) <= 5e-3, label + ": relative error " + std::to_string(rel_err(got, ref)));
    } catch (const Error& e) {
      check(false, label + ": " + e.what());
    }
  }
  // Sets of {max, sum} x {axis 0, axis 1} x {x, y} where the compiler gave one reduction another's values, written as reduce_sum or
  // -reduce_sum(-x), beside a node of both x and y. (All 255 sets were tried.)
  for (const int set : {85, 170, 174, 186, 255})
    for (const int beside : {0, 1, 2, 3}) {
      ut::Session s;
      const Shape sh{18, 37};
      const auto a = s.placeholder("x", sh), b = s.placeholder("y", sh);
      std::vector<const UOp*> roots;
      for (int k = 0; k < 8; k++)
        if (set >> k & 1) roots.push_back((k & 2 ? (k & 4 ? b : a).sum(k & 1) : (k & 4 ? b : a).max(k & 1)).uop());
      const auto both = beside < 2 ? a + b * 0.5 : a * b;
      roots.push_back((beside == 0 ? both : beside == 3 ? both.max(1) : both.swapaxes(0, 1)).uop());
      const std::map<std::string, Array> f{{"x", random_array(sh, 1)}, {"y", random_array(sh, 2)}};
      const std::string label = "reductions " + std::to_string(set) + " beside " + std::to_string(beside);
      try {
        const std::vector<Array> got = ANEModule::build(render_coreml(roots, for_ane()))->run(f);
        bool right = true;
        for (size_t k = 0; k < got.size(); k++) right &= rel_err(got[k], evaluate_array(roots[k], f)) <= 2e-2;
        check(right, label);
      } catch (const Error& e) {
        check(false, label + ": " + e.what());
      }
    }
  // The ANE's compiler refuses this at these shapes when the square is written mul(v, v)
  for (const Shape& sh : {Shape{16, 100}, Shape{45, 225}, Shape{54, 112}}) {
    ut::Session s;
    const auto v = s.placeholder("x", sh) + 1.0;
    const std::vector<const UOp*> roots{v.max(0).uop(), (v * v + 1.0).sqrt().max(1).uop()};
    const std::map<std::string, Array> f{{"x", random_array(sh, 1)}};
    const std::string label = "a sum's maximum and its square, " + to_string(sh);
    try {
      const std::vector<Array> got = ANEModule::build(render_coreml(roots, for_ane()))->run(f);
      for (size_t k = 0; k < got.size(); k++) check(rel_err(got[k], evaluate_array(roots[k], f)) <= 1e-2, label + ", output " + std::to_string(k));
    } catch (const Error& e) {
      check(false, label + ": " + e.what());
    }
  }
  const double inf = HUGE_VAL, nan = std::nan("");
  auto f8 = [](const std::vector<double>& v) { return Array::from_doubles(DType::Float32, {8}, v); };
  const UOp *x = g.var("x", DType::Float32, {8}), *y = g.var("y", DType::Float32, {8});
  try {
    // round takes ties away from zero, and a NaN is an infinity
    check(same(ANEModule::build(render_coreml({g.round(x)}, for_ane()))->run({{"x", f8({-2.5, -1.5, -0.5, 0.5, 1.5, 2.5, 2.4, -3.7})}})[0], f8({-3, -2, -1, 1, 2, 3, 2, -4})), "round");
    check(same(ANEModule::build(render_coreml({g.mul(x, y)}, for_ane()))->run({{"x", f8({nan, 1, 2, 3, -inf, inf, 0, 5})}, {"y", f8({1, nan, 3, -3, 5, -1, 2, 0})}})[0],
               f8({inf, inf, 6, -9, -inf, -inf, 0, 0})), "NaN and infinity");
    // one program, two modules alive at a time
    const CoreMLProgram p = render_coreml({g.add(x, y)}, for_ane());
    const std::map<std::string, Array> f{{"x", f8({1, 2, 3, 4, 5, 6, 7, 8})}, {"y", f8({8, 7, 6, 5, 4, 3, 2, 1})}};
    const auto a = ANEModule::build(p);
    auto b = ANEModule::build(p);
    const Array nine = f8({9, 9, 9, 9, 9, 9, 9, 9});
    check(same(a->run(f)[0], nine) && same(b->run(f)[0], nine), "one program built twice");
    b.reset();
    check(same(a->run(f)[0], nine), "after the other module is gone");
    for (int i = 0; i < 150; i++) {   // more than the 119 compilations some report as a process's limit
      const auto m = ANEModule::build(render_coreml({g.add(x, g.fconst(DType::Float32, i, {8}))}, for_ane()));
      if (m->run({{"x", f8({1, 2, 3, 4, 5, 6, 7, 8})}})[0].data[0].f != i + 1) throw Error("build " + std::to_string(i) + " gives another value");
    }
    check(true, "150 modules");
  } catch (const Error& e) {
    check(false, e.what());
  }

  if (argc > 1 && !std::strcmp(argv[1], "bench")) {
    const struct { int64_t m, k, n; } sizes[] = {{512, 512, 512}, {1024, 1024, 1024}, {2048, 2048, 2048}, {4096, 256, 256}, {1, 2048, 4096}, {1, 4096, 4096}, {128, 4096, 4096}};
    for (const auto& z : sizes) {
      ut::Session s;
      CoreMLOptions o;
      o.weights["w"] = random_array({z.k, z.n}, 2, .05);
      const auto root = ut::matmul(s.placeholder("x", {z.m, z.k}), s.placeholder("w", {z.k, z.n})).uop();
      const CoreMLProgram p = render_coreml({root}, o);
      o.ane = true;
      const std::map<std::string, Array> f{{"x", random_array({z.m, z.k}, 1)}};
      const auto a = ANEModule::build(render_coreml({root}, o));
      const auto c = CoreMLModule::build(p);
      const Array ref = c->run(f)[0];
      const double diff = rel_err(a->run(f)[0], ref), ta = a->time_ms(50), tc = c->time_ms(50);
      std::printf("matmul %lld x %lld x %lld: private %.3f ms (%.1f TFLOPS), Core ML %.3f ms, largest difference %.2g\n", static_cast<long long>(z.m),
                  static_cast<long long>(z.k), static_cast<long long>(z.n), ta, 2.0 * static_cast<double>(z.m * z.k * z.n) / ta / 1e9, tc, diff);
    }
  }
  std::printf("test_ane: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
