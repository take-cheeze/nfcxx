// nfcuop Core ML rendering (nfcuop_coreml.hpp): the cases of device_cases.hpp against the interpreter, in Float32 on the CPU and in
// Float16 on the units of the ANE; then graphs large enough for Core ML to place them on the ANE, where each must really run (plan())
// and agree with the interpreter; and what is refused. The rendering is checked anywhere, the runs on macOS 14.4 and later.
//   test_coreml bench    also times a matmul with constant weights on each compute unit
#include <cstdio>
#include <cstring>
#include <functional>

#include "device_cases.hpp"
#include "nfcuop_coreml.hpp"
#include "window_cases.hpp"

using namespace nfcuop;
using namespace device_cases;
using Units = CoreMLModule::Units;

static int checks = 0, failed = 0;
static void check(bool ok, const std::string& what) {
  checks++;
  if (!ok) { failed++; std::printf("FAIL %s\n", what.c_str()); }
}

// The cases outside what the header says is rendered.
static bool refused(const std::string& l) {
  for (const char* k : {"acosh", "asinh", "atan2", "expm1", "log1p", "i32 idiv", "i32 mod", "i32 and", "i32 or", "i32 xor", "i32 shl", "i32 shr",
                        "i8 arithmetic", "i64 add", "i64 mul", "i64 idiv", "i64 mod", "const root"})
    if (l == k) return true;
  return false;
}

static void run_case(const Case& c, bool here) {
  for (const bool fp16 : {false, true}) {
    const std::string who = c.label + (fp16 ? " (fp16)" : " (fp32)");
    CoreMLOptions o;
    o.fp16 = fp16;
    CoreMLProgram p;
    try {
      p = render_coreml(c.roots, o);
    } catch (const Error& e) {
      check(refused(c.label), who + ": " + e.what());
      continue;
    }
    check(!refused(c.label), who + ": not refused");
    if (c.matmuls > 0) check(p.matmuls == c.matmuls, who + ": " + std::to_string(p.matmuls) + " matmuls");
    if (!here || c.label == "max nan") continue;   // (unspecified in Core ML)
    if (fp16 && c.label == "elementwise and max") continue;   // its max skips NaN
    try {
      const auto m = CoreMLModule::build(p, fp16 ? Units::CPUAndANE : Units::CPUOnly);
      const std::vector<Array> got = m->run(c.feeds);
      for (size_t k = 0; k < got.size(); k++) {
        const Array ref = evaluate_array(c.roots[k], c.feeds);
        const double err = rel_err(got[k], ref);
        check(got[k].shape == ref.shape && err <= (fp16 ? 1e-2 : c.kind == Exact ? 1e-6 : 1e-5), who + " output " + std::to_string(k) + ": relative error " + std::to_string(err));
      }
    } catch (const Error& e) {
      check(false, who + ": " + e.what());
    }
  }
}

// f(r, q) of two [N, N] products r = x @ w and q = w @ x, which bring the graph to the ANE; w is fed, or constant weights. At most
// 1% of the elements may be off by more than tol: a comparison of numbers that Float16 makes equal goes either way.
static void on_ane(const char* label, const char* op, double tol, const std::function<const UOp*(Graph&, const UOp*, const UOp*, const UOp*)>& f) {
  const int64_t N = 512;
  static const Array xa = random_array({N, N}, 3), wa = random_array({N, N}, 4, .05);
  auto product = [&](const Array& a, const Array& b) {   // the interpreter takes minutes for these
    std::vector<double> z(static_cast<size_t>(N * N), 0);
    for (int64_t i = 0; i < N; i++)
      for (int64_t k = 0; k < N; k++)
        for (int64_t j = 0; j < N; j++) z[static_cast<size_t>(i * N + j)] += a.data[static_cast<size_t>(i * N + k)].f * b.data[static_cast<size_t>(k * N + j)].f;
    return Array::from_doubles(DType::Float32, {N, N}, z);
  };
  static const Array ra = product(xa, wa), qa = product(wa, xa);
  for (const bool weights : {false, true}) {
    const std::string who = std::string("on the ANE: ") + label + (weights ? " (weights)" : "");
    try {
      Graph g;
      auto mm = [&](const UOp* a, const UOp* b) {
        const Shape s{N, N, N};
        return g.reshape(g.reduce_sum(g.mul(g.expand(g.reshape(a, {N, N, 1}), s), g.expand(g.reshape(b, {1, N, N}), s)), {1}), {N, N});
      };
      const UOp *x = g.var("x", DType::Float32, {N, N}), *w = g.var("w", DType::Float32, {N, N});
      const UOp* root = f(g, mm(x, w), mm(w, x), w);
      const Array ref = evaluate_array(f(g, g.var("r", DType::Float32, {N, N}), g.var("q", DType::Float32, {N, N}), w), {{"r", ra}, {"q", qa}, {"w", wa}});
      CoreMLOptions o;
      if (weights) o.weights["w"] = wa;
      const auto m = CoreMLModule::build(render_coreml({root}, o));
      const Array got = m->run({{"x", xa}, {"w", wa}})[0];
      bool placed = false;
      std::string where;
      for (const auto& pl : m->plan())
        if (pl.op == op || pl.op == std::string("ios16.") + op) { placed |= pl.device == "ANE"; where += " " + pl.device; }
      check(placed, who + ": " + op + " is planned on" + (where.empty() ? " nothing" : where));
      size_t bad = 0;
      for (size_t i = 0; i < ref.data.size(); i++) bad += !(std::fabs(got.data[i].f - ref.data[i].f) <= tol * (1 + std::fabs(ref.data[i].f)));
      check(got.shape == ref.shape && bad * 100 <= ref.data.size(), who + ": " + std::to_string(bad) + " of " + std::to_string(ref.data.size()) + " elements are wrong");
    } catch (const Error& e) {
      check(false, who + ": " + e.what());
    }
  }
}

int main(int argc, char** argv) {
  std::string why;
  bool ane = false;
  const bool here = coreml_available(&why, &ane);
  Graph g;
  for (Case& c : op_cases(g)) {
    // Int32 overflow is unspecified in Core ML (macOS 26 wraps, macOS 15 saturates): these run on operands that stay in range
    if (c.label == "i32 add" || c.label == "i32 mul" || c.label == "i32 neg")
      for (auto& f : c.feeds)
        for (Scalar& v : f.second.data) v = Scalar::from_int(DType::Int32, v.i % 30011);
    run_case(c, here);
  }
  std::deque<ut::Session> ss;
  for (const Case& c : net_cases(ss)) run_case(c, here);

  bool threw = false;
  try { render_coreml({g.neg(g.var("six", DType::Float32, {2, 2, 2, 2, 2, 2}))}); } catch (const Error&) { threw = true; }
  check(threw, "6 dimensions are refused");
  threw = false;
  CoreMLOptions wrong;
  wrong.weights["none"] = random_array({2}, 1);
  try { render_coreml({g.neg(g.var("x", DType::Float32, {8}))}, wrong); } catch (const Error&) { threw = true; }
  check(threw, "weights without a variable are refused");

  // Weights in 8 bits (tests/uop/test_ane.cpp has more, and 4 bits)
  {
    ut::Session s;
    const Array x = random_array({5, 128}, 1), w = random_array({128, 96}, 2, .05);
    CoreMLOptions o;
    o.weights["w"] = w;
    const auto product = ut::matmul(s.placeholder("x", {5, 128}), s.placeholder("w", {128, 96})).uop();
    for (const int bits : {4, 6}) {
      o.weight_bits = bits;
      threw = false;
      try { render_coreml({product}, o); } catch (const Error&) { threw = true; }
      check(threw, std::to_string(bits) + "-bit weights are refused without CoreMLOptions::ane");
    }
    o.weight_bits = 8;
    const CoreMLProgram p = render_coreml({product}, o);
    check(p.compressed == 1 && p.weights.size() < 128 * 96 * 3 / 2, "8-bit weights: " + std::to_string(p.weights.size()) + " bytes");
    const Array ref = evaluate_array(product, {{"x", x}, {"w", w}});
    if (here)
      for (const Units u : {Units::CPUOnly, Units::CPUAndANE}) {
        try {
          const double err = rel_err(CoreMLModule::build(p, u)->run({{"x", x}})[0], ref);
          check(err > 1e-4 && err <= 1e-2, "8-bit weights: error " + std::to_string(err));
        } catch (const Error& e) {
          check(false, std::string("8-bit weights: ") + e.what());
        }
      }
  }

  // Core ML's CPU code takes these Float16 maxima over a part of the row, beside a matmul and a reshape, if they are rendered as they are
  if (here) {
    const struct { Shape s, axes; } maxima[] = {{{40, 256}, {1}}, {{308, 320}, {1}}, {{1, 1024}, {1}}, {{20, 1024}, {0, 1}}, {{3, 20, 256}, {2}}, {{3, 20, 256}, {0, 2}},
                                               {{20, 16, 16}, {1, 2}}, {{20, 256, 2}, {1, 2}}, {{2, 3, 5, 4, 256}, {4}}, {{2, 3, 5, 4, 256}, {1, 3, 4}}, {{1024}, {0}}};
    for (const auto& c : maxima) {
      const std::string who = "max of " + to_string(c.s) + " over " + to_string(c.axes) + " beside a matmul and a reshape";
      try {
        ut::Session s;
        const ut::Tensor p = ut::matmul(s.placeholder("a", {20, 30}), s.placeholder("b", {30, 40})).reshape({800});
        const UOp* m = g.reduce_max(g.var("y", DType::Float32, c.s), c.axes);
        const Array y = random_array(c.s, 11);
        const Array got = CoreMLModule::build(render_coreml({m, p.uop()}), Units::CPUOnly)->run({{"y", y}, {"a", random_array({20, 30}, 1)}, {"b", random_array({30, 40}, 2)}})[0];
        const Array ref = evaluate_array(m, {{"y", y}});
        check(got.shape == ref.shape && rel_err(got, ref) <= 1e-2, who + ": relative error " + std::to_string(rel_err(got, ref)));
      } catch (const Error& e) {
        check(false, who + ": " + e.what());
      }
    }
  }

  if (ane) {
    using G = Graph;
    using U = const UOp*;
    auto c = [](G& g, U like, double v) { return g.fconst(DType::Float32, v, like->shape); };
    auto num = [](G& g, U b) { return g.cast(b, DType::Float32); };
    on_ane("r", "matmul", 1e-2, [&](G&, U r, U, U) { return r; });
    // the ANE compiler computes less(constant, y) as less(y, constant)
    on_ane("0 < r", "greater", 1e-2, [&](G& g, U r, U, U) { return num(g, g.cmplt(c(g, r, 0), r)); });
    on_ane("r < 0", "less", 1e-2, [&](G& g, U r, U, U) { return num(g, g.cmplt(r, c(g, r, 0))); });
    on_ane("r < q", "less", 1e-2, [&](G& g, U r, U q, U) { return num(g, g.cmplt(r, q)); });
    on_ane("where(0 < r, r, 0)", "select", 1e-2, [&](G& g, U r, U, U) { return g.where(g.cmplt(c(g, r, 0), r), r, c(g, r, 0)); });
    on_ane("where(w < r, r, q)", "select", 1e-2, [&](G& g, U r, U q, U w) { return g.where(g.cmplt(w, r), r, q); });
    on_ane("where(2 w < r, r, q)", "select", 1e-2, [&](G& g, U r, U q, U w) { return g.where(g.cmplt(g.add(w, w), r), r, q); });
    on_ane("round(r) != 1", "not_equal", 1e-2, [&](G& g, U r, U, U) { return num(g, g.cmpne(g.round(r), c(g, r, 1))); });
    on_ane("2 - r", "sub", 1e-2, [&](G& g, U r, U, U) { return g.sub(c(g, r, 2), r); });
    on_ane("w - r", "sub", 1e-2, [&](G& g, U r, U, U w) { return g.sub(w, r); });
    on_ane("2 / (3 + r^2)", "real_div", 1e-2, [&](G& g, U r, U, U) { return g.fdiv(c(g, r, 2), g.add(c(g, r, 3), g.mul(r, r))); });
    on_ane("w / (3 + r^2)", "real_div", 1e-2, [&](G& g, U r, U, U w) { return g.fdiv(w, g.add(c(g, r, 3), g.mul(r, r))); });
    on_ane("max(r, 0)", "maximum", 1e-2, [&](G& g, U r, U, U) { return g.max(r, c(g, r, 0)); });
    on_ane("exp2", "exp2", 1e-2, [&](G& g, U r, U, U) { return g.exp2(r); });
    on_ane("sin", "sin", 1e-2, [&](G& g, U r, U, U) { return g.alu(Op::Sin, {r}); });
    on_ane("atan", "atan", 3e-2, [&](G& g, U r, U, U) { return g.alu(Op::Atan, {r}); });
    on_ane("round", "round", 1e-2, [&](G& g, U r, U, U) { return g.round(r); });
    on_ane("sqrt", "sqrt", 1e-2, [&](G& g, U r, U, U) { return g.sqrt(g.mul(r, r)); });
    on_ane("log2", "log", 1e-2, [&](G& g, U r, U, U) { return g.alu(Op::Log2, {g.add(g.mul(r, r), c(g, r, 0.1))}); });
    on_ane("sum", "reduce_sum", 5e-2,   // 512 terms of both signs, which cancel
            [&](G& g, U r, U, U) { return g.reduce_sum(r, {1}); });
    on_ane("max of rows", "reduce_min", 1e-2, [&](G& g, U r, U, U) { return g.reduce_max(r, {1}); });
    on_ane("pad", "pad", 1e-2, [&](G& g, U r, U, U) { return g.pad(r, {1, 2}, {3, 4}); });
    on_ane("flip", "reverse", 1e-2, [&](G& g, U r, U, U) { return g.flip(r, {0, 1}); });
    on_ane("shrink", "slice_by_size", 1e-2, [&](G& g, U r, U, U) { return g.shrink(r, {3, 5}, {501, 500}); });
    on_ane("softmax", "exp2", 1e-2, [&](G& g, U r, U, U) {
      U e = g.exp2(g.sub(r, g.expand(g.reduce_max(r, {1}), r->shape)));
      return g.fdiv(e, g.expand(g.reduce_sum(e, {1}), r->shape));
    });
  }

  // Four Float16 reductions or more, one of them a sum: a second program, with products for the sums. CoreMLModule may run that on the
  // ANE only, and then all of its products there; the reductions of the other one only if fewer than four of them are on the ANE.
  {
    auto reductions = [](ut::Session& s, const Shape& sh, const std::string& which) {
      const ut::Tensor x = s.placeholder("x", sh), y = s.placeholder("y", sh);
      std::vector<const UOp*> r;
      for (char k : which) r.push_back((k == 'm' ? x.max(0) : k == 'M' ? x.max(1) : k == 's' ? x.sum(0) : k == 'S' ? x.sum(1) : k == 'n' ? y.sum(0) : k == 'N' ? y.sum(1) : k == 'l' ? y.max(0) : k == 'L' ? y.max(1) : x * y).uop());
      return r;
    };
    const struct { const char* which; bool fp16, two; } sets[] = {{"mMs", true, false}, {"mMsS", true, true}, {"mMlL", true, false}, {"mMsS", false, false}, {"sSnN", true, true}};
    for (const auto& c : sets)
      for (const Shape& sh : {Shape{30, 50}, Shape{512, 1024}}) {
        ut::Session s;
        CoreMLOptions o;
        o.fp16 = c.fp16;
        const CoreMLProgram p = render_coreml(reductions(s, sh, c.which), o);
        check(p.ane_model.empty() != c.two && p.ane_text.empty() != c.two, std::string("reductions ") + c.which + " of " + to_string(sh) + ": the program for the ANE");
      }
    if (here)
      for (const Units units : ane ? std::vector<Units>{Units::CPUOnly, Units::All, Units::CPUAndANE} : std::vector<Units>{Units::CPUOnly, Units::CPUAndANE})
        for (const Shape& sh : {Shape{40, 60}, Shape{1000, 1024}})
          for (const char* which : {"MSLN*", "mslm*", "mMsSnN", "sSnN*"}) {
            const std::string who = std::string("reductions ") + which + " of " + to_string(sh) + " on units " + std::to_string(static_cast<int>(units));
            try {
              ut::Session s;
              const std::vector<const UOp*> roots = reductions(s, sh, which);
              const std::map<std::string, Array> feeds{{"x", random_array(sh, 21)}, {"y", random_array(sh, 22)}};
              const CoreMLProgram p = render_coreml(roots);
              const auto m = CoreMLModule::build(p, units);
              const std::vector<Array> got = m->run(feeds);
              for (size_t k = 0; k < roots.size(); k++) {
                const Array ref = evaluate_array(roots[k], feeds);
                double err = 0;
                for (size_t i = 0; i < ref.data.size(); i++) err = std::max(err, std::fabs(got[k].data[i].f - ref.data[i].f) / (4 + std::fabs(ref.data[i].f)));
                check(got[k].shape == ref.shape && err <= 2e-2, who + ": output " + std::to_string(k) + " is off by " + std::to_string(err));
              }
              if (!ane) continue;
              const bool products = m->program().text != p.text;
              int elsewhere = 0, there = 0;
              for (const auto& pl : m->plan()) {
                elsewhere += pl.op.find("matmul") != std::string::npos && pl.device != "ANE";
                there += pl.op.find("reduce_") != std::string::npos && pl.device == "ANE";
              }
              check(products ? elsewhere == 0 && units != Units::CPUOnly : there < 4, who + ": sums and maxima are where they are right");
            } catch (const Error& e) {
              check(false, who + ": " + e.what());
            }
          }
  }

  // What is split: weights of a size the ANE reads slowly, and long sums; not the same weights with many rows, or in Float32
  const struct { int64_t m, k, n; bool fp16; int want; } splits[] = {
      {1, 4096, 2048, true, 2}, {128, 2048, 4096, true, 2}, {129, 2048, 4096, true, 1}, {1, 4096, 2048, false, 1}, {1, 4096, 1536, true, 1}, {128, 8192, 16, true, 2}, {128, 8192, 16, false, 1}};
  for (const auto& c : splits) {
    ut::Session s;
    CoreMLOptions o;
    o.fp16 = c.fp16;
    o.weights["w"] = Array::from_doubles(DType::Float32, {c.k, c.n}, std::vector<double>(static_cast<size_t>(c.k * c.n), 0.5));
    const CoreMLProgram p = render_coreml({ut::matmul(s.placeholder("x", {c.m, c.k}), s.placeholder("w", {c.k, c.n})).uop()}, o);
    const size_t bytes = static_cast<size_t>(c.k * c.n) * (c.fp16 ? 2 : 4);
    check(p.matmuls == c.want && p.weights.size() >= bytes && p.weights.size() < bytes + 1024,
          "split " + std::to_string(c.m) + "x" + std::to_string(c.k) + "x" + std::to_string(c.n) + ": " + std::to_string(p.matmuls) + " matmuls, " + std::to_string(p.weights.size()) + " bytes");
  }
  {
    CoreMLOptions o;
    o.ane = true;
    const UOp *x = g.var("t", DType::Float32, {8});
    const CoreMLProgram p = render_coreml({g.alu(Op::Acosh, {x})}, o);
    check(p.half && p.ane && p.text.find("fp32") == std::string::npos, "a program for the ANE alone is Float16");
    const CoreMLProgram q = render_coreml({g.sqrt(x)});
    check(q.half && !q.ane && q.text.find("fp32") == std::string::npos, "a Float16 program has Float16 inputs and outputs");
    o.ane = o.fp16 = false;
    check(!render_coreml({g.sqrt(x)}, o).half, "a Float32 program has Float32 inputs and outputs");
    bool refused = false;
    try { CoreMLModule::build(p); } catch (const Error&) { refused = true; }
    check(refused, "CoreMLModule refuses a program for the ANE alone");
  }
  // Outputs that are a reshape: Core ML's CPU code ended the process at the first ones
  for (const int64_t W : {14, 16, 18, 19})
    for (const int form : {0, 1, 2}) {
      if (!here) continue;
      ut::Session s;
      const auto x = s.placeholder("x", {1, 4, 6, W}), t = form == 0 ? x * 2.0 : form == 1 ? (x + 1.0).relu() : x.exp();
      const auto y = t.reshape({2, 2, 6 * W});
      CoreMLOptions o;
      o.fp16 = false;
      const std::map<std::string, Array> f{{"x", random_array({1, 4, 6, W}, 1)}};
      check(rel_err(CoreMLModule::build(render_coreml({y.uop()}, o), Units::CPUOnly)->run(f)[0], evaluate_array(y.uop(), f)) <= 1e-5, "a reshape as output, " + std::to_string(form));
    }
  // Convolutions and poolings: the rendering in Float32 on the CPU and in Float16 where Core ML places it
  for (const auto& w : window_cases::windows())
    for (const bool fp16 : {false, true}) {
      CoreMLOptions o;
      o.fp16 = fp16;
      o.weights = w.weights;
      const std::string who = w.label + (fp16 ? " (fp16)" : " (fp32)");
      try {
        const CoreMLProgram p = render_coreml(w.roots, o);
        // (in Float32 the patches are a conv: that form is for the ANE)
        check(p.windows == w.windows || (!fp16 && p.windows > 0 && w.label.find("14,14") != std::string::npos), who + ": " + std::to_string(p.windows) + " windows");
        if (!here || (fp16 && !ane)) continue;
        const double err = rel_err(CoreMLModule::build(p, fp16 ? Units::CPUAndANE : Units::CPUOnly)->run(w.feeds)[0], evaluate_array(w.roots[0], w.all()));
        check(err <= (fp16 ? 2e-2 : 1e-5), who + ": relative error " + std::to_string(err));
      } catch (const Error& e) {
        check(false, who + ": " + e.what());
      }
    }
  if (ane && argc > 1 && !std::strcmp(argv[1], "bench")) {
    const struct { const char* name; Units u; } units[] = {{"CPU", Units::CPUOnly}, {"CPU+GPU", Units::CPUAndGPU}, {"CPU+ANE", Units::CPUAndANE}};
    for (const int64_t N : {512, 1024, 2048}) {
      ut::Session s;
      CoreMLOptions o;
      o.weights["w"] = random_array({N, N}, 2, .05);
      const CoreMLProgram p = render_coreml({ut::matmul(s.placeholder("x", {N, N}), s.placeholder("w", {N, N})).uop()}, o);
      for (const auto& u : units) {
        const auto m = CoreMLModule::build(p, u.u);
        m->run({{"x", random_array({N, N}, 1)}});
        const double ms = m->time_ms(20);
        std::string where;
        for (const auto& pl : m->plan()) if (pl.op.find("matmul") != std::string::npos) where = pl.device;
        std::printf("matmul %lld, %s: %.2f ms, %.2f TFLOPS (the matmul on the %s)\n", static_cast<long long>(N), u.name, ms,
                    2.0 * static_cast<double>(N * N * N) / ms / 1e9, where.c_str());
      }
    }
  }
  if (!here) std::printf("SKIP the Core ML runs: %s\n", why.c_str());
  else if (!ane) std::printf("SKIP the ANE runs: no Neural Engine here\n");
  std::printf("test_coreml: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
