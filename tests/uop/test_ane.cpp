// ANEModule (nfcuop_ane.hpp, experimental): the Float32 cases of device_cases.hpp, all of each on the Neural Engine, against the
// interpreter; the functions CoreMLOptions::ane composes, over their domains; the ANE's own answers for ties, NaN and infinity; split products; and modules built again and again.
// SKIP without the private framework or without an ANE.
//   test_ane bench    also times a matmul with constant weights against CoreMLModule
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "device_cases.hpp"
#include "nfcuop_ane.hpp"
#include "nfcuop_raw.hpp"
#include "window_cases.hpp"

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
  // Weights in 8 and 4 bits: the interpreter on the weights rounded here in the same way gives the same, to Float16's error. `split`: products
  // of the program; the size that is slow to read is that of the stored weights. A column of zeros, and one whose scale Float16 cannot hold.
  const struct { int64_t m, k, n; bool flip; int bits, split; } stored[] = {{3, 64, 96, false, 8, 1}, {3, 64, 96, true, 8, 1}, {3, 64, 96, false, 4, 1}, {200, 130, 70, true, 4, 1},
      {2, 2048, 4096, false, 8, 1}, {2, 4096, 4096, false, 8, 2}, {2, 4096, 4096, true, 4, 1}, {2, 8200, 1024, false, 8, 3}};
  for (const auto& c : stored) {
    ut::Session s;
    CoreMLOptions o = for_ane();
    o.weight_bits = c.bits;
    const Array x = random_array({c.m, c.k}, 1);
    Array w = random_array(c.flip ? Shape{c.n, c.k} : Shape{c.k, c.n}, 2, .05), rounded = w;
    auto place = [&](int64_t l, int64_t j) { return static_cast<size_t>(c.flip ? j * c.k + l : l * c.n + j); };
    for (int64_t j = 0; j < c.n; j++) {
      for (int64_t l = 0; l < c.k; l++) {
        Scalar& v = w.data[place(l, j)];
        if (j == 1) v.f = 0;
        if (j == 2) v.f = l % 2 ? 1e-9 : -1e-9;
      }
      const int64_t part = c.k >= 8192 ? 2752 : c.k;   // a long sum is of parts (Renderer::split_sum), each with scales of its own
      for (int64_t from = 0; from < c.k; from += part) {
        const int64_t to = std::min(c.k, from + part);
        double top = 0;
        for (int64_t l = from; l < to; l++) top = std::max(top, std::fabs(w.data[place(l, j)].f));
        const int most = c.bits == 8 ? 127 : 7;
        const double scale = float_of_half(half_of(static_cast<float>(top / most)));
        for (int64_t l = from; l < to; l++) {
          const double q = scale == 0 ? 0 : std::nearbyint(static_cast<float>(w.data[place(l, j)].f) / static_cast<float>(scale));
          rounded.data[place(l, j)].f = scale * std::max<double>(-most, std::min<double>(most, q));
        }
      }
    }
    o.weights["w"] = w;
    const std::string label = std::to_string(c.bits) + " bits, " + std::to_string(c.m) + "x" + std::to_string(c.k) + "x" + std::to_string(c.n) + (c.flip ? " turned" : "");
    const auto W = s.placeholder("w", w.shape);
    try {
      const CoreMLProgram p = render_coreml({ut::matmul(s.placeholder("x", x.shape), c.flip ? W.swapaxes(0, 1) : W).uop()}, o);
      check(p.matmuls == c.split && p.compressed == c.split, label + ": " + std::to_string(p.matmuls) + " products, " + std::to_string(p.compressed) + " compressed");
      check(p.weights.size() < static_cast<size_t>(c.k * c.n * c.bits / 8 + 2 * c.split * c.n + 1024), label + ": " + std::to_string(p.weights.size()) + " bytes");
      const Array got = ANEModule::build(p)->run({{"x", x}})[0];
      double most = 0, off = 0;
      for (int64_t i = 0; i < c.m; i++)
        for (int64_t j = 0; j < c.n; j++) {
          double t = 0;
          for (int64_t l = 0; l < c.k; l++) t += x.data[static_cast<size_t>(i * c.k + l)].f * rounded.data[place(l, j)].f;
          most = std::max(most, std::fabs(t));
          const double d = std::fabs(t - got.data[static_cast<size_t>(i * c.n + j)].f);
          if (!(d <= off)) off = d;
        }
      check(off <= 5e-3 * most, label + ": error " + std::to_string(off / most));
    } catch (const Error& e) {
      check(false, label + ": " + e.what());
    }
  }
  {   // small weights, and weights that no product reads, stay as they are
    ut::Session s;
    CoreMLOptions sum = for_ane(), small = for_ane();
    sum.weight_bits = small.weight_bits = 8;
    sum.weights["w"] = random_array({64, 96}, 2);
    small.weights["v"] = random_array({96, 8}, 3);
    const auto x = s.placeholder("x", {64, 96});
    check(render_coreml({(x + s.placeholder("w", {64, 96})).uop()}, sum).compressed == 0, "weights in a sum");
    check(render_coreml({ut::matmul(x, s.placeholder("v", {96, 8})).uop()}, small).compressed == 0, "small weights");
  }
  // Convolutions and poolings
  for (const auto& w : window_cases::windows()) {
    CoreMLOptions o = for_ane();
    o.weights = w.weights;
    try {
      const CoreMLProgram p = render_coreml(w.roots, o);
      check(p.windows == w.windows, w.label + ": " + std::to_string(p.windows) + " windows");
      const double err = rel_err(ANEModule::build(p)->run(w.feeds)[0], evaluate_array(w.roots[0], w.all()));
      check(err <= 1e-2, w.label + ": relative error " + std::to_string(err));
    } catch (const Error& e) {
      check(false, w.label + ": " + e.what());
    }
  }
  {   // with weights in 8 and 4 bits: random ones, so an error of the rounding's size
    const auto w = window_cases::window({"Conv", {1, 32, 20, 20}, {32, 32, 3, 3}, {1, 1}, {1, 1, 1, 1}, {1, 1}}, 9);
    const Array ref = evaluate_array(w.roots[0], w.all());
    for (const int bits : {8, 4}) {
      CoreMLOptions o = for_ane();
      o.weights = w.weights;
      o.weight_bits = bits;
      const CoreMLProgram p = render_coreml(w.roots, o);
      const double err = rel_err(ANEModule::build(p)->run(w.feeds)[0], ref);
      check(p.windows == 1 && p.compressed == 1 && err <= (bits == 8 ? 0.02 : 0.3), "a conv with weights in " + std::to_string(bits) + " bits: relative error " + std::to_string(err));
    }
  }
  // The maximum of two multiples of x, which the compiler makes a leaky ReLU, wrong for some: max(x, 2 * x), max(-x, 0 * x)
  for (const double p : {-2.0, -1.0, -0.5, 0.0, 0.5, 1.0, 2.0})
    for (const double q : {-2.0, -1.0, -0.5, 0.0, 0.5, 1.0, 2.0}) {
      ut::Session s;
      const auto x = s.placeholder("x", {8, 40}), y = ut::maximum(x * p, x * q);
      const std::map<std::string, Array> f{{"x", random_array({8, 40}, 1)}};
      check(rel_err(ANEModule::build(render_coreml({y.uop()}, for_ane()))->run(f)[0], evaluate_array(y.uop(), f)) <= 2e-3,
            "max(" + std::to_string(p) + " x, " + std::to_string(q) + " x)");
    }
  // A product per group whose weights are a reshape of the constant, with as many groups as inner elements, came out wrong
  for (const int64_t G : {2, 3}) {
    ut::Session s;
    const auto x = s.placeholder("x", {1, G * G, 10, 10}), w = s.placeholder("w", {G * 4, G, 1, 1});
    CoreMLOptions o = for_ane();
    o.weights = {{"w", random_array({G * 4, G, 1, 1}, 1)}};
    const auto y = ut::matmul(w.reshape({G, 4, G}), x.reshape({G, G, 100})).reshape({1, G * 4, 10, 10});
    std::map<std::string, Array> f{{"x", random_array({1, G * G, 10, 10}, 2)}};
    const Array got = ANEModule::build(render_coreml({y.uop()}, o))->run(f)[0];
    f["w"] = o.weights["w"];
    check(rel_err(got, evaluate_array(y.uop(), f)) <= 5e-3, "a product per group, " + std::to_string(G) + " groups");
  }
  // A state: c' = c / 2 + x, beside an output that reads it, for some shapes
  for (const Shape& sh : {Shape{8, 64}, Shape{3, 37}, Shape{2, 4, 5, 33}, Shape{70}}) {
    ut::Session s;
    const auto vx = s.placeholder("x", sh), vc = s.placeholder("c", sh), next = vc * 0.5 + vx;
    const std::string label = "a state of " + to_string(sh);
    try {
      const auto m = ANEModule::build(render_coreml({(vc + 1.0).uop(), next.uop()}, for_ane()), {{"c", 1}});
      const Array a = random_array(sh, 1), b = random_array(sh, 2);
      Array c = a, one = a;
      for (Scalar& v : c.data) v.f = 0;
      for (int step = 0; step < 7; step++) {
        const Array& in = step % 2 ? a : b;
        std::map<std::string, Array> f{{"x", in}};
        if (step == 4) f["c"] = c = b;   // given for one run
        if (step == 5) m->write("c", c = a);
        for (size_t k = 0; k < c.data.size(); k++) { one.data[k].f = c.data[k].f + 1; c.data[k].f = c.data[k].f / 2 + in.data[k].f; }
        const std::vector<Array> got = m->run(f);
        check(got[1].data.empty() && got[1].shape == sh && rel_err(got[0], one) <= 2e-3, label + ", run " + std::to_string(step) + ": the other output");
        check(rel_err(m->read("c"), c) <= 2e-3, label + ", run " + std::to_string(step));
      }
      // raw: null inputs keep what is there, null outputs are not read
      std::vector<float> to(c.data.size(), -7), sum(c.data.size());
      m->run_raw({nullptr, nullptr}, {nullptr, to.data()});
      m->run_raw({nullptr, to.data()}, {sum.data(), nullptr});
      bool right = true;
      for (size_t k = 0; k < to.size(); k++) right &= std::fabs(to[k] - (c.data[k].f / 2 + b.data[k].f)) <= 2e-2 && std::fabs(sum[k] - to[k] - 1) <= 2e-2;
      check(right, label + ": raw");
    } catch (const Error& e) {
      check(false, label + ": " + e.what());
    }
  }
  {
    ut::Session s;
    const auto c = s.placeholder("c", {8}), d = s.placeholder("d", {4});
    const CoreMLProgram p = render_coreml({(c + 1.0).uop(), (c + 1.0).uop(), (d + 1.0).uop(), (c * 2.0).uop()}, for_ane());
    auto refused = [&](const std::map<std::string, int>& state, const std::string& why) {
      try { ANEModule::build(p, state); check(false, "accepted: " + why); }
      catch (const Error& e) { check(std::string(e.what()).find(why) != std::string::npos, why + ": " + e.what()); }
    };
    refused({{"x", 0}}, "not an input");
    refused({{"c", 4}}, "no output 4");
    refused({{"c", 2}}, "another shape");
    refused({{"c", 0}}, "another output too");
    refused({{"c", 3}, {"d", 3}}, "another shape");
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
    for (const auto& z : sizes)
      if (z.m <= 128) {
        std::printf("matmul %lld x %lld x %lld:", static_cast<long long>(z.m), static_cast<long long>(z.k), static_cast<long long>(z.n));
        for (const int bits : {16, 8, 4}) {
          ut::Session s;
          CoreMLOptions o = for_ane();
          o.weight_bits = bits;
          o.weights["w"] = random_array({z.k, z.n}, 2, .05);
          const auto m = ANEModule::build(render_coreml({ut::matmul(s.placeholder("x", {z.m, z.k}), s.placeholder("w", {z.k, z.n})).uop()}, o));
          m->run({{"x", random_array({z.m, z.k}, 1)}});
          std::printf(" %d bits %.3f ms", bits, m->time_ms(200));
        }
        std::printf("\n");
      }
    // A state of 2048 x n beside one row, as a cache is: whole runs, where the state stays and where it goes to the host and back
    for (const int64_t n : {512, 2048}) {
      ut::Session s;
      const auto x = s.placeholder("x", {1, n}), c = s.placeholder("c", {2048, n});
      const auto m = ANEModule::build(render_coreml({(c * 0.5 + x).uop(), ut::matmul(x, c.swapaxes(0, 1)).uop()}, for_ane()), {{"c", 0}});
      std::vector<float> cache(static_cast<size_t>(2048 * n)), row(static_cast<size_t>(n)), y(2048);
      auto us = [&](const std::vector<const void*>& in, const std::vector<void*>& out) {
        std::vector<double> ts;
        for (int k = 0; k < 100; k++) {
          const auto t0 = std::chrono::steady_clock::now();
          m->run_raw(in, out);
          ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        std::sort(ts.begin(), ts.end());
        return ts[50];
      };
      const double stays = us({nullptr, row.data()}, {nullptr, y.data()}), goes = us({cache.data(), row.data()}, {cache.data(), y.data()});
      std::printf("a state of 2048 x %lld: %.3f ms a run, %.3f ms if the host has it\n", static_cast<long long>(n), stays, goes);
    }
  }
  std::printf("test_ane: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
