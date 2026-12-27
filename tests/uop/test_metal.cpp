// nfcuop Metal rendering (nfcuop_metal.hpp): every case of device_cases.hpp on the GPU against the interpreter, with and without the
// matmul kernels, and what is refused. The rendering is checked anywhere; without a Metal GPU the runs are skipped (SKIP).
//   test_metal bench    also times a [2048, 2048] matmul
#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <functional>
#include <cstdio>
#include <cstring>
#include <set>
#include <tuple>

#include "device_cases.hpp"
#include "nfcuop_metal.hpp"

using namespace nfcuop;
using namespace device_cases;

static int checks = 0, failed = 0;
static void check(bool ok, const std::string& what) {
  checks++;
  if (!ok) { failed++; std::printf("FAIL %s\n", what.c_str()); }
}

static int labelled(const MetalProgram& p, const std::string& start) {
  return static_cast<int>(std::count_if(p.kernels.begin(), p.kernels.end(), [&](const MetalKernel& k) { return k.label.rfind(start, 0) == 0; }));
}
static bool flash(const MetalProgram& p) { return labelled(p, "flash[") > 0; }

static void run_case(const Case& c, bool gpu) {
  std::vector<Array> ref;
  for (const UOp* r : c.roots) ref.push_back(evaluate_array(r, c.feeds));
  for (const int mode : {0, 1, 2}) {
    const bool mm = mode > 0, fp16 = mode == 2;
    const std::string who = c.label + (fp16 ? " (fp16)" : mm ? " (matmul)" : "");
    try {
      const MetalProgram p = render_metal(c.roots, {mm, fp16, {}});
      if (!mm) check(p.matmuls == 0, who + ": matmul kernels with matmul off");
      else if (c.matmuls >= 0) check(p.matmuls == (flash(p) ? c.matmuls - 1 : c.matmuls),   // (an attention's two are one kernel)
 who + ": " + std::to_string(p.matmuls) + " matmul kernels");
      if (!gpu) continue;
      const auto m = MetalModule::build(p);
      for (int round = 0; round < 2; round++) {   // the buffers are kept: a second run gives the same
        const std::vector<Array> got = m->run(c.feeds);
        for (size_t k = 0; k < ref.size(); k++) {
          const bool ok = c.kind == Exact ? same(got[k], ref[k]) : rel_err(got[k], ref[k]) <= (fp16 && p.matmuls ? 2e-3 : c.kind == Reorder ? 2e-6 : 1e-5);
          check(ok && got[k].shape == ref[k].shape, who + " output " + std::to_string(k) + ": relative error " + std::to_string(rel_err(got[k], ref[k])));
        }
      }
      check(m->kernel_us().size() == p.kernels.size(), who + ": kernel times");
    } catch (const Error& e) {
      check(false, who + ": " + e.what());
    }
  }
}

// Matmuls of fp16 operands: the kernels each graph gets, by label, and its values.
static void fp16_case(const char* who, const std::vector<const UOp*>& roots, const std::map<std::string, Array>& feeds, const std::set<std::string>& half_inputs,
                      int fp16, int mixed, int copies, bool gpu) {
  try {
    const MetalProgram p = render_metal(roots, {true, true, half_inputs});
    int both = 0, one = 0, copy = 0;
    for (const MetalKernel& k : p.kernels) {
      both += k.label.rfind("matmul[simd fp16] ", 0) == 0;
      one += k.label.rfind("matmul[simd fp16/32] ", 0) == 0;
      copy += k.label.rfind("RESHAPE", 0) == 0 && k.label.find("[h]") != std::string::npos;
    }
    check(both == fp16 && one == mixed && copy == copies,
          std::string(who) + ": " + std::to_string(both) + " fp16, " + std::to_string(one) + " mixed, " + std::to_string(copy) + " copies");
    if (!gpu) return;
    const std::vector<Array> got = MetalModule::build(p)->run(feeds);
    const std::vector<Array> ref = MetalModule::build(render_metal(roots))->run(feeds);   // (checked against the interpreter above)
    for (size_t k = 0; k < ref.size(); k++) {
      const double err = rel_err(got[k], ref[k]);
      check(err <= 2e-3, std::string(who) + " output " + std::to_string(k) + ": relative error " + std::to_string(err));
    }
  } catch (const Error& e) {
    check(false, std::string(who) + ": " + e.what());
  }
}

// The kernels made for speed, at the edges of their blocks: each graph in Float32 and with halves, against the interpreter. `kernels`: how
// many the program has; `label`: the start of the one asked for.
static void edge_case(const std::string& who, const std::vector<const UOp*>& roots, const std::map<std::string, Array>& feeds, size_t kernels, const char* label, bool gpu) {
  try {
    std::vector<Array> ref;
    for (const UOp* r : roots) ref.push_back(evaluate_array(r, feeds));
    for (const bool fp16 : {false, true}) {
      const std::string w = who + (fp16 ? " (fp16)" : "");
      MetalOptions o;
      o.fp16 = fp16;
      if (fp16)
        for (const auto& f : feeds) if (f.first != "m") o.half_inputs.insert(f.first);
      const MetalProgram p = render_metal(roots, o);
      check(p.kernels.size() == kernels && labelled(p, label) == 1, w + ": " + std::to_string(p.kernels.size()) + " kernels, the first " + p.kernels[0].label);
      if (!gpu) continue;
      const std::vector<Array> got = MetalModule::build(p)->run(feeds);
      for (size_t k = 0; k < ref.size(); k++) {
        const double err = rel_err(got[k], ref[k]);
        check(err <= (fp16 ? 3e-3 : 1e-5) && got[k].shape == ref[k].shape, w + ": relative error " + std::to_string(err));
      }
    }
  } catch (const Error& e) {
    check(false, who + ": " + e.what());
  }
}

static ut::Tensor attend(const ut::Tensor& scores, const ut::Tensor& v) { return ut::matmul(scores.softmax(static_cast<int>(scores.shape().size()) - 1), v); }

static void edge_cases(bool gpu) {
  // packed products: whole blocks, cut ones, one and two SIMD-groups a side, K tails, either operand transposed, batches, an offset
  unsigned seed = 100;
  for (const auto& z : std::vector<std::array<int64_t, 3>>{{64, 64, 64}, {65, 33, 63}, {9, 17, 130}, {130, 16, 24}, {31, 9, 97}, {128, 100, 40}, {8, 40, 70}, {70, 40, 17}})
    for (const int t : {0, 1, 2, 3}) {
      ut::Session s;
      const int64_t M = z[0], K = z[1], N = z[2];
      const Shape sa = t & 1 ? Shape{K, M} : Shape{M, K}, sb = t & 2 ? Shape{N, K} : Shape{K, N};
      auto a = s.placeholder("a", sa), b = s.placeholder("b", sb);
      const std::string who = "product " + std::to_string(M) + "x" + std::to_string(K) + "x" + std::to_string(N) + (t & 1 ? " a^T" : "") + (t & 2 ? " b^T" : "");
      edge_case(who, {ut::matmul(t & 1 ? a.transpose({1, 0}) : a, t & 2 ? b.transpose({1, 0}) : b).uop()}, {{"a", random_array(sa, seed)}, {"b", random_array(sb, seed + 1)}}, 1,
                "matmul[simd", gpu);
      seed += 2;
    }
  {
    ut::Session s;   // batches between the rows and the columns: no operand has a stride of 1 along M
    auto a = s.placeholder("a", {40, 3, 20}), b = s.placeholder("b", {3, 20, 50});
    edge_case("product, batch inside", {ut::matmul(a.transpose({1, 0, 2}), b).uop()}, {{"a", random_array({40, 3, 20}, 1)}, {"b", random_array({3, 20, 50}, 2)}}, 1, "matmul[simd", gpu);
  }
  // vectors: a dot product per result, a sum of rows, tails of both, a batch
  for (const auto& z : std::vector<std::array<int64_t, 2>>{{128, 256}, {131, 300}, {33, 40}, {300, 20}, {1000, 129}})
    for (const int t : {0, 1, 2, 3}) {
      ut::Session s;
      const int64_t R = z[0], K = z[1];
      const bool row = t & 1, tr = t & 2;   // x @ W or W @ x; W transposed
      const Shape sw = row != tr ? Shape{K, R} : Shape{R, K}, sx = row ? Shape{1, K} : Shape{K, 1};
      auto w = s.placeholder("w", sw), x = s.placeholder("x", sx);
      const auto W = tr ? w.transpose({1, 0}) : w;
      edge_case("vector " + std::to_string(R) + ", " + std::to_string(K) + " kind " + std::to_string(t), {(row ? ut::matmul(x, W) : ut::matmul(W, x)).uop()},
                {{"w", random_array(sw, seed)}, {"x", random_array(sx, seed + 1)}}, 1, "matmul[simd", gpu);
      seed += 2;
    }
  {
    ut::Session s;
    edge_case("vector, batch", {ut::matmul(s.placeholder("w", {5, 70, 90}), s.placeholder("x", {5, 90, 1})).uop()}, {{"w", random_array({5, 70, 90}, 3)}, {"x", random_array({5, 90, 1}, 4)}}, 1,
              "matmul[simd", gpu);
  }
  // attention: whole blocks and cut ones, few rows, wide heads (one block's memory for K and V), a mask that hides keys, a scale
  struct At { int64_t B, M, KP, D, N; bool mask; };
  for (const At& a : std::vector<At>{{2, 64, 64, 16, 16, false}, {3, 70, 77, 20, 12, true}, {1, 5, 100, 8, 40, false}, {2, 33, 96, 128, 128, true}, {2, 200, 65, 33, 9, false}}) {
    ut::Session s;
    const Shape sq{a.B, a.M, a.D}, sk{a.B, a.KP, a.D}, sv{a.B, a.KP, a.N}, sm{a.M, a.KP};
    std::map<std::string, Array> f{{"q", random_array(sq, seed)}, {"k", random_array(sk, seed + 1)}, {"v", random_array(sv, seed + 2)}};
    auto e = ut::matmul(s.placeholder("q", sq), s.placeholder("k", sk).transpose({0, 2, 1})) * (2.0 / static_cast<double>(a.D));
    if (a.mask) {   // each row sees the keys from some place on: its max rises late, from -inf
      Array m = random_array(sm, seed + 3);
      for (int64_t r = 0; r < a.M; r++)
        for (int64_t c = 0; c < a.KP; c++) m.data[static_cast<size_t>(r * a.KP + c)].f = c >= (r * 7) % a.KP ? 0.0 : -INFINITY;
      f.emplace("m", m);
      e = e + s.placeholder("m", sm);
    }
    edge_case("attention " + std::to_string(a.M) + "x" + std::to_string(a.N) + " keys " + std::to_string(a.KP), {attend(e, s.placeholder("v", sv)).uop()}, f, 1, "flash[simd", gpu);
    seed += 4;
  }
  {   // probabilities that are an output too, or that two products read, keep their own kernels
    ut::Session s;
    const Shape sq{40, 16}, sk{80, 16};
    const std::map<std::string, Array> f{{"q", random_array(sq, 5)}, {"k", random_array(sk, 6)}};
    const auto p = ut::matmul(s.placeholder("q", sq), s.placeholder("k", sk).transpose({1, 0})).softmax(1);
    const MetalProgram r = render_metal({ut::matmul(p, s.placeholder("k", sk)).uop(), p.uop()});
    check(!flash(r) && r.matmuls == 2, "attention whose probabilities are an output is not fused");
    if (gpu) {
      const auto got = MetalModule::build(r)->run(f);
      check(rel_err(got[0], evaluate_array(ut::matmul(p, s.placeholder("k", sk)).uop(), f)) <= 1e-5 && rel_err(got[1], evaluate_array(p.uop(), f)) <= 1e-5, "its values");
    }
  }
  // softmax: a kernel per row, a length with and without a tail; NaN, infinities and a row that is all -inf give what the interpreter gives
  for (const int64_t L : {64, 100, 1024}) {
    ut::Session s;
    Array x = random_array({9, L}, seed++);
    if (L == 100) {
      x.data[3].f = NAN;
      x.data[105].f = INFINITY;
      x.data[205].f = -INFINITY;
      for (size_t k = 300; k < 400; k++) x.data[k].f = -INFINITY;
    }
    const auto y = s.placeholder("x", {9, L}).softmax(1);
    const MetalProgram p = render_metal({y.uop()});
    check(p.kernels.size() == 1 && p.kernels[0].label.find(" [row 2") != std::string::npos, "softmax of " + std::to_string(L) + ": " + p.kernels[0].label);
    if (gpu) check(rel_err(MetalModule::build(p)->run({{"x", x}})[0], evaluate_array(y.uop(), {{"x", x}})) <= 1e-5, "softmax of " + std::to_string(L));
  }
  {   // an attention over the same: a NaN score, and a row with every key hidden
    ut::Session s;
    Array m = random_array({16, 96}, 1);
    for (Scalar& d : m.data) d.f = 0;
    for (size_t k = 96; k < 192; k++) m.data[k].f = -INFINITY;
    m.data[5 * 96 + 70].f = NAN;
    m.data[6 * 96 + 40].f = INFINITY;
    const auto q = s.placeholder("q", {16, 16}), k = s.placeholder("k", {96, 16});
    const auto y = attend(ut::matmul(q, k.transpose({1, 0})) * 0.1 + s.placeholder("m", {16, 96}), k);
    edge_case("attention with NaN and infinities", {y.uop()}, {{"q", random_array({16, 16}, 7)}, {"k", random_array({96, 16}, 8)}, {"m", m}}, 1, "flash[simd", gpu);
  }
  {   // outputs that are one node in several shapes: one is its buffer
    ut::Session s;
    const auto a = s.placeholder("a", {40, 24}), b = s.placeholder("b", {24, 40});
    const auto c = ut::matmul(a, b);
    const std::map<std::string, Array> f{{"a", random_array({40, 24}, 9)}, {"b", random_array({24, 40}, 10)}};
    const std::vector<const UOp*> roots{c.reshape({1600}).uop(), c.uop(), (c + 1.0).uop(), c.uop()};
    const MetalProgram p = render_metal(roots);
    check(p.matmuls == 1, "a product in several shapes: " + std::to_string(p.matmuls) + " products");
    if (gpu) {
      const auto got = MetalModule::build(p)->run(f);
      for (size_t k = 0; k < roots.size(); k++) check(got[k].shape == roots[k]->shape && rel_err(got[k], evaluate_array(roots[k], f)) <= 1e-5, "a product in several shapes, output " + std::to_string(k));
    }
  }
}

// State on the device: c' = c / 2 + x beside an output that reads c, and weights given once.
static void state_cases() {
  ut::Session s;
  const Shape sh{9, 21};
  const auto x = s.placeholder("x", sh), c = s.placeholder("c", sh), w = s.placeholder("w", {21, 5}), next = c * 0.5 + x;
  const MetalProgram p = render_metal({ut::matmul(c, w).uop(), next.uop(), next.uop()});
  const auto m = MetalModule::build(p, {{"c", 1}});
  const Array a = random_array(sh, 1), b = random_array(sh, 2), ws = random_array({21, 5}, 3);
  Array now = a;
  for (Scalar& v : now.data) v.f = 0;
  bool threw = false;
  try { m->run({{"x", a}}); } catch (const Error&) { threw = true; }
  check(threw, "weights that were never given");
  m->write("w", ws);
  for (int step = 0; step < 7; step++) {
    std::map<std::string, Array> f{{"x", step % 2 ? a : b}};
    if (step == 4) f["c"] = now = b;   // given for one run
    if (step == 5) m->write("c", now = a);
    const std::string who = "state, run " + std::to_string(step);
    const std::vector<Array> got = m->run(f);
    f["w"] = ws;
    f["c"] = now;
    check(rel_err(got[0], evaluate_array(ut::matmul(c, w).uop(), f)) <= 1e-5, who + ": the other output");
    now = evaluate_array(next.uop(), f);
    check(got[1].data.empty() && got[1].shape == sh && rel_err(got[2], now) <= 1e-6 && rel_err(m->read("c"), now) <= 1e-6, who);
    if (step == 2) { m->time_ms(3); m->kernel_us(); check(rel_err(m->read("c"), now) <= 1e-6, "timing leaves the state"); }
  }
  // raw: null inputs keep what is there, null outputs are not read
  std::vector<float> to(now.data.size(), -7), y(45);
  std::vector<const void*> in(3, nullptr);
  m->run_raw(in, {nullptr, to.data(), nullptr});
  now = evaluate_array(next.uop(), {{"x", b}, {"c", now}});
  bool right = true;
  for (size_t k = 0; k < to.size(); k++) right &= std::fabs(to[k] - now.data[k].f) <= 1e-5;
  m->run_raw(in, {y.data(), nullptr, nullptr});
  const Array ref = evaluate_array(ut::matmul(c, w).uop(), {{"c", now}, {"w", ws}});
  for (size_t k = 0; k < y.size(); k++) right &= std::fabs(y[k] - ref.data[k].f) <= 1e-4;
  check(right, "state: raw");

  auto refused = [](const MetalProgram& q, const std::map<std::string, int>& state, const std::string& what) {
    try { MetalModule::build(q, state); check(false, "accepted: " + what); }
    catch (const Error& e) { check(std::string(e.what()).find(what) != std::string::npos, what + ": " + e.what()); }
  };
  refused(p, {{"z", 1}}, "no input z");
  refused(p, {{"c", 3}}, "no output 3");
  refused(p, {{"c", 0}}, "another shape");
  refused(p, {{"c", 1}, {"x", 1}}, "of two states");
  refused(render_metal({ut::matmul(c, w).uop(), next.uop()}, {true, true, {"w"}}), {{"w", 1}}, "in 16 bits");
}

int main(int argc, char** argv) {
  std::string why;
  const bool gpu = metal_available(&why);
  Graph g;
  for (const Case& c : op_cases(g)) run_case(c, gpu);
  std::deque<ut::Session> ss;
  for (const Case& c : net_cases(ss)) run_case(c, gpu);
  edge_cases(gpu);
  if (gpu) state_cases();

  {
    ut::Session s;
    auto a = s.placeholder("a", {37, 72}), b = s.placeholder("b", {72, 45}), w = s.placeholder("w", {56, 45});
    const std::map<std::string, Array> f{{"a", random_array({37, 72}, 1)}, {"b", random_array({72, 45}, 2)}, {"w", random_array({56, 45}, 3)}};
    auto ab = ut::matmul(a, b * 0.5);   // both b * 0.5 and the product are read by products only: stored as halves
    fp16_case("chain", {ut::matmul(ab, w.transpose({1, 0})).uop()}, f, {}, 0, 2, 0, gpu);
    fp16_case("chain, half inputs", {ut::matmul(ab, w.transpose({1, 0})).uop()}, f, {"a", "w"}, 2, 0, 0, gpu);
    fp16_case("chain, read by another kernel", {ut::matmul(ab, w.transpose({1, 0})).uop(), (ab * 3.0).uop()}, f, {"a", "w"}, 2, 0, 0, gpu);
    fp16_case("half input read by another kernel", {ut::matmul(a, b).uop(), (a * 2.0).max(1).uop()}, f, {"a", "b"}, 1, 0, 0, gpu);
    fp16_case("batch", {ut::matmul(s.placeholder("p", {3, 20, 24}), s.placeholder("q", {3, 24, 33})).uop()},
              {{"p", random_array({3, 20, 24}, 4)}, {"q", random_array({3, 24, 33}, 5)}}, {"p", "q"}, 1, 0, 0, gpu);
    auto x = s.placeholder("x", {260, 40}), y = s.placeholder("y", {40, 270});   // large enough to copy
    fp16_case("inputs copied", {ut::matmul(x, y).uop()}, {{"x", random_array({260, 40}, 6)}, {"y", random_array({40, 270}, 7)}}, {}, 1, 0, 2, gpu);
    auto r = x + 1.0;   // an output that a product reads: its kernel writes the 16-bit copy too
    fp16_case("operand also an output", {ut::matmul(r, y).uop(), r.uop()}, {{"x", random_array({260, 40}, 6)}, {"y", random_array({40, 270}, 7)}}, {}, 1, 0, 1, gpu);
    auto c = ut::matmul(x, y);   // the same for a product
    fp16_case("product also an output", {c.uop(), ut::matmul(c, s.placeholder("z", {270, 50})).uop()},
              {{"x", random_array({260, 40}, 6)}, {"y", random_array({40, 270}, 7)}, {"z", random_array({270, 50}, 8)}}, {}, 2, 0, 3, gpu);
  }
  for (const auto& [why2, fp16, roots, half] : std::vector<std::tuple<const char*, bool, std::vector<const UOp*>, std::set<std::string>>>{
           {"a half input without fp16 is refused", false, {g.neg(g.var("x", DType::Float32, {8}))}, {"x"}},
           {"a half input that is not there is refused", true, {g.neg(g.var("x", DType::Float32, {8}))}, {"z"}},
           {"a half input that is an output is refused", true, {g.var("x", DType::Float32, {8}), g.neg(g.var("x", DType::Float32, {8}))}, {"x"}}}) {
    bool refused = false;
    try { render_metal(roots, {true, fp16, half}); } catch (const Error&) { refused = true; }
    check(refused, why2);
  }

  bool threw = false;
  try { render_metal({g.neg(g.var("d", DType::Float64, {2}))}); } catch (const Error&) { threw = true; }
  check(threw, "Float64 is refused");
  threw = false;   // a kernel that reads more buffers than Metal binds
  const UOp* sum = g.var("v0", DType::Float32, {4});
  for (int i = 1; i < 40; i++) sum = g.add(sum, g.var("v" + std::to_string(i), DType::Float32, {4}));
  try { render_metal({sum}); } catch (const Error&) { threw = true; }
  check(threw, "a kernel of 41 buffers is refused");

  if (gpu && argc > 1 && !std::strcmp(argv[1], "bench")) {
    {   // a cache of 2048 x 1024 beside weights of 4096 x 1024: whole runs, where they stay and where they go to the host and back
      ut::Session s;
      const auto w = s.placeholder("w", {4096, 1024}), c = s.placeholder("c", {2048, 1024}), x = s.placeholder("x", {1, 1024});
      const MetalProgram p = render_metal({ut::matmul(x, w.transpose({1, 0})).uop(), (c + x).uop()});
      const auto stays = MetalModule::build(p, {{"c", 1}}), goes = MetalModule::build(p);
      const std::vector<float> cache(2048 * 1024), weights(4096 * 1024), row(1024);
      std::vector<float> next(cache.size()), out(4096);
      std::vector<const void*> in;
      for (const CInput& i : p.inputs) in.push_back(i.name == "w" ? weights.data() : i.name == "c" ? cache.data() : row.data());
      stays->run_raw(in, {out.data(), nullptr});
      std::vector<const void*> later;
      for (const CInput& i : p.inputs) later.push_back(i.name == "x" ? row.data() : nullptr);
      auto median = [](const std::function<void()>& f) {
        std::vector<double> t;
        for (int i = 0; i < 41; i++) {
          const auto t0 = std::chrono::steady_clock::now();
          f();
          t.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        }
        std::sort(t.begin(), t.end());
        return t[20];
      };
      std::printf("a cache of 8 MB and weights of 16 MB: %.3f ms a run", median([&] { stays->run_raw(later, {out.data(), nullptr}); }));
      std::printf(", %.3f ms if the host has them\n", median([&] { goes->run_raw(in, {out.data(), next.data()}); }));
    }
    for (const int64_t N : {512, 1024, 2048, 4096}) {
      const struct { const char* name; MetalOptions o; } modes[] = {{"fp32", {true, false, {}}}, {"fp16, inputs copied", {true, true, {}}}, {"fp16, half inputs", {true, true, {"a", "b"}}}};
      for (const auto& mode : modes) {
        ut::Session s;
        const MetalProgram p = render_metal({ut::matmul(s.placeholder("a", {N, N}), s.placeholder("b", {N, N})).uop()}, mode.o);
        const auto m = MetalModule::build(p);
        const std::vector<float> zeros(static_cast<size_t>(N * N));
        std::vector<float> out(zeros.size());
        m->run_raw({zeros.data(), zeros.data()}, {out.data()});
        std::vector<double> total;   // the GPU time of all the kernels, warm
        for (int i = 0; i < 25; i++) {
          double us = 0;
          for (double t : m->kernel_us()) us += t;
          if (i >= 5) total.push_back(us);
        }
        std::sort(total.begin(), total.end());
        std::printf("matmul %lld on %s, %s: %.2f ms, %.2f TFLOPS\n", static_cast<long long>(N), m->device_name().c_str(), mode.name, total[10] / 1e3,
                    2.0 * static_cast<double>(N * N * N) / total[10] / 1e6);
      }
    }
  }
  if (!gpu) std::printf("SKIP the Metal runs: %s\n", why.c_str());
  std::printf("test_metal: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
