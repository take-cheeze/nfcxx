// nfcuop Metal rendering (nfcuop_metal.hpp): every case of device_cases.hpp on the GPU against the interpreter, with and without the
// matmul kernels, and what is refused. The rendering is checked anywhere; without a Metal GPU the runs are skipped (SKIP).
//   test_metal bench    also times a [2048, 2048] matmul
#include <algorithm>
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

static void run_case(const Case& c, bool gpu) {
  std::vector<Array> ref;
  for (const UOp* r : c.roots) ref.push_back(evaluate_array(r, c.feeds));
  for (const int mode : {0, 1, 2}) {
    const bool mm = mode > 0, fp16 = mode == 2;
    const std::string who = c.label + (fp16 ? " (fp16)" : mm ? " (matmul)" : "");
    try {
      const MetalProgram p = render_metal(c.roots, {mm, fp16, {}});
      if (!mm) check(p.matmuls == 0, who + ": matmul kernels with matmul off");
      else if (c.matmuls >= 0) check(p.matmuls == c.matmuls, who + ": " + std::to_string(p.matmuls) + " matmul kernels");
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

int main(int argc, char** argv) {
  std::string why;
  const bool gpu = metal_available(&why);
  Graph g;
  for (const Case& c : op_cases(g)) run_case(c, gpu);
  std::deque<ut::Session> ss;
  for (const Case& c : net_cases(ss)) run_case(c, gpu);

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
