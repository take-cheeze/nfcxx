// ANEModule (nfcuop_ane.hpp, experimental): the Float32 cases of device_cases.hpp, all of each on the Neural Engine, against the
// interpreter; what the ANE's compiler refuses; the ANE's own answers for ties, NaN and infinity; and modules built again and again.
// SKIP without the private framework or without an ANE.
//   test_ane bench    also times a matmul with constant weights against CoreMLModule
#include <cstdio>
#include <cstring>

#include "device_cases.hpp"
#include "nfcuop_ane.hpp"

using namespace nfcuop;
using namespace device_cases;

static int checks = 0, failed = 0;
static void check(bool ok, const std::string& what) {
  checks++;
  if (!ok) { failed++; std::printf("FAIL %s\n", what.c_str()); }
}

// Integers and Bools as inputs or outputs, and functions the ANE lacks (Core ML runs these on the CPU).
static bool refused(const Case& c) {
  for (const char* k : {"acos", "asin", "atanh", "cosh", "sinh", "tan"})
    if (c.label == k) return true;
  for (const UOp* r : c.roots)
    if (r->dtype != DType::Float32) return true;
  for (const auto& f : c.feeds)
    if (f.second.dtype != DType::Float32) return true;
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
    if (c.label == "round" || c.label == "max nan" || c.label == "mul inf" || c.label == "elementwise and max") continue;   // NaN and ties: below
    CoreMLProgram p;
    try { p = render_coreml(c.roots); } catch (const Error&) { continue; }   // (test_coreml checks these)
    try {
      const auto m = ANEModule::build(p);
      check(!refused(c), c.label + ": not refused");
      const std::vector<Array> got = m->run(c.feeds);
      for (size_t k = 0; k < got.size(); k++) {
        const Array ref = evaluate_array(c.roots[k], c.feeds);
        const double err = rel_err(got[k], ref);
        check(got[k].shape == ref.shape && err <= 3e-3, c.label + " output " + std::to_string(k) + ": relative error " + std::to_string(err));
      }
    } catch (const Error& e) {
      check(refused(c), c.label + ": " + e.what());
    }
  }
  const double inf = HUGE_VAL, nan = std::nan("");
  auto f8 = [](const std::vector<double>& v) { return Array::from_doubles(DType::Float32, {8}, v); };
  const UOp *x = g.var("x", DType::Float32, {8}), *y = g.var("y", DType::Float32, {8});
  try {
    // round takes ties away from zero, and a NaN is an infinity
    check(same(ANEModule::build(render_coreml({g.round(x)}))->run({{"x", f8({-2.5, -1.5, -0.5, 0.5, 1.5, 2.5, 2.4, -3.7})}})[0], f8({-3, -2, -1, 1, 2, 3, 2, -4})), "round");
    check(same(ANEModule::build(render_coreml({g.mul(x, y)}))->run({{"x", f8({nan, 1, 2, 3, -inf, inf, 0, 5})}, {"y", f8({1, nan, 3, -3, 5, -1, 2, 0})}})[0],
               f8({inf, inf, 6, -9, -inf, -inf, 0, 0})), "NaN and infinity");
    // one program, two modules alive at a time
    const CoreMLProgram p = render_coreml({g.add(x, y)});
    const std::map<std::string, Array> f{{"x", f8({1, 2, 3, 4, 5, 6, 7, 8})}, {"y", f8({8, 7, 6, 5, 4, 3, 2, 1})}};
    const auto a = ANEModule::build(p);
    auto b = ANEModule::build(p);
    const Array nine = f8({9, 9, 9, 9, 9, 9, 9, 9});
    check(same(a->run(f)[0], nine) && same(b->run(f)[0], nine), "one program built twice");
    b.reset();
    check(same(a->run(f)[0], nine), "after the other module is gone");
    for (int i = 0; i < 150; i++) {   // more than the 119 compilations some report as a process's limit
      const auto m = ANEModule::build(render_coreml({g.add(x, g.fconst(DType::Float32, i, {8}))}));
      if (m->run({{"x", f8({1, 2, 3, 4, 5, 6, 7, 8})}})[0].data[0].f != i + 1) throw Error("build " + std::to_string(i) + " gives another value");
    }
    check(true, "150 modules");
  } catch (const Error& e) {
    check(false, e.what());
  }

  if (argc > 1 && !std::strcmp(argv[1], "bench")) {
    for (const int64_t N : {512, 1024, 2048}) {
      ut::Session s;
      CoreMLOptions o;
      o.weights["w"] = random_array({N, N}, 2, .05);
      const CoreMLProgram p = render_coreml({ut::matmul(s.placeholder("x", {N, N}), s.placeholder("w", {N, N})).uop()}, o);
      const std::map<std::string, Array> f{{"x", random_array({N, N}, 1)}};
      const auto a = ANEModule::build(p);
      const auto c = CoreMLModule::build(p);
      const double diff = rel_err(a->run(f)[0], c->run(f)[0]), ta = a->time_ms(50), tc = c->time_ms(50);
      std::printf("matmul %lld: private %.3f ms (%.1f TFLOPS), Core ML %.3f ms, largest difference %.2g\n", static_cast<long long>(N), ta,
                  2.0 * static_cast<double>(N * N * N) / ta / 1e9, tc, diff);
    }
  }
  std::printf("test_ane: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
