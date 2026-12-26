// Custom operators (nfcuop_custom.hpp, nfcuop_cuda_graph.hpp, nfcuop_tensor_core.hpp; docs/notes/uop-custom-ops.md): the graph, its ONNX
// file, the steps, the interpreter, and the same graphs on a GPU. The tensor-core product must give the bits of its model.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <random>

#include "nfcuop_cuda_graph.hpp"
#include "nfcuop_tensor_core.hpp"

using namespace nfcuop;
using hir::Attribute;

static int checks = 0, failed = 0;
#define CHECK(cond)                                                                        \
  do {                                                                                     \
    checks++;                                                                              \
    if (!(cond)) { failed++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
  } while (0)

template <class F> static std::string refusal(F f) {
  try { f(); } catch (const Error& e) { return e.what(); }
  return "";
}
static bool has(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

static Array normal(const Shape& shape, uint32_t seed, double scale = 1.0) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> nd(0.0, scale);
  std::vector<double> v(static_cast<size_t>(numel(shape)));
  for (double& x : v) x = static_cast<float>(nd(rng));
  return Array::from_doubles(DType::Float32, shape, v);
}

static uint32_t bits(const Scalar& s) {
  const float f = static_cast<float>(s.f);
  uint32_t u;
  std::memcpy(&u, &f, 4);
  return f != f ? 0x7fffffffu : u;   // NaNs are one
}
static int different(const Array& a, const Array& b) {
  if (a.shape != b.shape || a.dtype != b.dtype) return -1;
  int n = 0;
  for (size_t i = 0; i < a.data.size(); i++) n += is_float(a.dtype) ? bits(a.data[i]) != bits(b.data[i]) : a.data[i].i != b.data[i].i;
  return n;
}

// test::SortRows: x [R, C] -> each row sorted, and where each element came from (Int32)
// test::Momentum: (state, grad), attribute decay -> state * decay + grad in the state's place, and the largest |state| (scratch memory)
static void register_test_ops() {
  hir::CustomOp sort;
  sort.infer = [](const hir::Node&, const std::vector<hir::TensorType>& in) -> std::vector<hir::TensorType> {
    if (in.size() != 1 || in[0].shape.size() != 2 || in[0].dtype != DType::Float32) throw Error("SortRows: takes one Float32 matrix");
    return {in[0], {DType::Int32, in[0].shape}};
  };
  sort.eval = [](const hir::Node&, const std::vector<Array>& in) -> std::vector<Array> {
    Array v = in[0], at(DType::Int32, in[0].shape, std::vector<Scalar>(in[0].data.size()));
    const size_t C = static_cast<size_t>(v.shape[1]);
    for (size_t r = 0; r < v.data.size(); r += C)
      for (size_t i = 0; i < C; i++) {
        size_t rank = 0;
        for (size_t j = 0; j < C; j++) rank += in[0].data[r + j].f < in[0].data[r + i].f || (in[0].data[r + j].f == in[0].data[r + i].f && j < i);
        v.data[r + rank] = in[0].data[r + i];
        at.data[r + rank] = Scalar::from_int(DType::Int32, static_cast<int64_t>(i));
      }
    return {v, at};
  };
  hir::register_custom_op("test", "SortRows", sort);
  register_cuda_op("test", "SortRows", [](const CudaNode& n) {
    const Shape s = n.graph.value(n.node.inputs[0]).shape;
    CudaCustom c;
    c.source = "#define R " + std::to_string(s[0]) + "\n#define C " + std::to_string(s[1]) + R"(
__global__ void sort_rows(const float* x, float* v, int* at) {
  const int r = blockIdx.x, i = threadIdx.x;
  int rank = 0;
  for (int j = 0; j < C; j++) rank += x[r * C + j] < x[r * C + i] || (x[r * C + j] == x[r * C + i] && j < i);
  v[r * C + rank] = x[r * C + i];
  at[r * C + rank] = i;
}
static cudaError_t go(void* const* b, cudaStream_t s) { sort_rows<<<R, C, 0, s>>>((const float*)b[0], (float*)b[1], (int*)b[2]); return cudaGetLastError(); }
)";
    c.entry = "go";
    return c;
  });
  hir::CustomOp mom;
  mom.infer = [](const hir::Node& n, const std::vector<hir::TensorType>& in) -> std::vector<hir::TensorType> {
    if (in.size() != 2 || in[0].shape != in[1].shape || in[0].dtype != DType::Float32 || in[1].dtype != DType::Float32) throw Error("Momentum: takes a state and a gradient of one shape");
    if (!n.has_attr("decay")) throw Error("Momentum: needs decay");
    return {in[0], {DType::Float32, {hir::Dim(1)}}};
  };
  mom.eval = [](const hir::Node& n, const std::vector<Array>& in) -> std::vector<Array> {
    Array s = in[0];
    float top = 0;
    const float d = static_cast<float>(n.attr_float("decay", 0));
    for (size_t i = 0; i < s.data.size(); i++) {
      const float p = static_cast<float>(s.data[i].f) * d, q = p + static_cast<float>(in[1].data[i].f);
      s.data[i] = Scalar::from_double(DType::Float32, q);
      top = std::max(top, std::fabs(q));
    }
    return {s, Array::from_doubles(DType::Float32, {1}, {top})};
  };
  mom.in_place = [](const hir::Node&) { return std::vector<std::pair<int, int>>{{0, 0}}; };
  hir::register_custom_op("test", "Momentum", mom);
  register_cuda_op("test", "Momentum", [](const CudaNode& n) {
    const int64_t size = numel(n.graph.value(n.node.inputs[0]).shape);
    CudaCustom c;
    c.source = "#define S " + std::to_string(size) + "\n#define DECAY " + std::to_string(n.node.attr_float("decay", 0)) + R"(f
__global__ void step(float* s, const float* g, float* top) {   // the state is updated where it is: s is input 0 and output 0
  const int i = blockIdx.x * 64 + threadIdx.x;
  if (i >= S) return;
  s[i] = s[i] * DECAY + g[i];
  top[i] = fabsf(s[i]);
}
__global__ void largest(const float* top, float* out) { float m = 0; for (int i = 0; i < S; i++) m = fmaxf(m, top[i]); *out = m; }
static cudaError_t go(void* const* b, cudaStream_t s) {
  if (b[0] != b[2]) return cudaErrorInvalidValue;
  step<<<(S + 63) / 64, 64, 0, s>>>((float*)b[0], (const float*)b[1], (float*)b[4]);
  largest<<<1, 1, 0, s>>>((const float*)b[4], (float*)b[3]);
  return cudaGetLastError();
}
)";
    c.entry = "go";
    c.scratch_bytes = size * 4;
    return c;
  });
}

struct Case {
  std::string label;
  hir::Graph g;
  std::vector<int> out;
  std::map<std::string, Array> feeds;
  CudaGraphOptions opt;
  std::vector<Array> ref;
};

int main() {
  register_test_ops();
  register_tensor_core_cuda();
  std::vector<Case> cases;
  {  // custom operators between ONNX ones, one after the other, a second output read and not read, an initializer read by a custom node
    hir::Graph g;
    const int x = g.add_input("x", DType::Float32, {5, 24}), st = g.add_input("st", DType::Float32, {5, 24});
    const int w = g.add_initializer("w", normal({5, 24}, 1)), two = g.add_initializer("two", Array::from_doubles(DType::Float32, {}, {2}));
    const int y = g.add_node("Mul", {g.add_node("Add", {x, w}), two});
    const std::vector<int> s = g.add_custom_node("test", "SortRows", {y}, {}, {"sorted", "from"}, "sorter");
    const int z = g.add_node("Sub", {s[0], y});   // y is of the step before the sort
    const std::vector<int> m1 = g.add_custom_node("test", "Momentum", {st, z}, {Attribute::Float("decay", 0.5)}, {"st1"});
    const std::vector<int> m2 = g.add_custom_node("test", "Momentum", {m1[0], w}, {Attribute::Float("decay", 0.25)}, {"st2"});
    const std::vector<int> m3 = g.add_custom_node("test", "Momentum", {m2[0], z}, {Attribute::Float("decay", 0.75)});
    // m1's and m2's states are read after m2 and m3 took them: copies
    const int again = g.add_node("Add", {g.add_node("Add", {g.add_node("Mul", {m2[0], m3[1]}), m1[1]}), m1[0]});
    const std::vector<int> out = {m3[0], again, s[1]};
    CHECK(m1.size() == 2 && g.producer(m1[1]) == g.producer(m1[0]) && g.nodes()[static_cast<size_t>(g.producer(s[0]))].name == "sorter");
    CHECK(has(g.str(), "%sorted, %from = test::SortRows(") && has(g.str(), " : float32[5,24], int32[5,24]"));
    const std::vector<GraphStep> plan = plan_steps(g, out);
    int custom = 0;
    for (const GraphStep& p : plan) custom += p.node >= 0;
    CHECK(custom == 4 && plan.size() == 7);   // y; sort; z; m1; m2; m3; again
    CHECK(plan[2].reads == std::vector<int>({y, s[0]}));   // z's step reads y, which the first step stored
    const std::map<std::string, Array> feeds = {{"x", normal({5, 24}, 2)}, {"st", normal({5, 24}, 3)}};
    std::map<std::string, Array> values;
    const std::vector<Array> ref = evaluate_steps(g, out, feeds, &values);
    CHECK(values.count("sorted") && values.at("sorted").data[0].f <= values.at("sorted").data[1].f && values.count("st1"));
    // the ONNX file and back
    const std::string file = g.to_onnx(out);
    CHECK(has(file, "test") && has(file, "SortRows"));
    std::vector<int> o2;
    const hir::Graph h = hir::Graph::from_onnx(file, &o2);
    CHECK(h.to_onnx(o2) == file);
    const std::vector<Array> back = evaluate_steps(h, o2, feeds);
    for (size_t k = 0; k < ref.size(); k++) CHECK(different(ref[k], back[k]) == 0);
    hir::Graph merged = g;
    CHECK(merged.merge_onnx(file) == out && merged.nodes().size() == g.nodes().size());
    cases.push_back({"steps", g, out, feeds, {}, ref});
    // refusals
    ut::Session session;
    CHECK(has(refusal([&] { hir::Lowerer(g, session).get(out[0]); }), "has no lowering"));
    CHECK(has(refusal([&] { g.add_custom_node("test", "Nothing", {x}); }), "not registered"));
    CHECK(has(refusal([&] { g.add_custom_node("test", "SortRows", {x}, {}, {"n1", "x"}); }), "duplicate") && g.find_value("n1") < 0);
    CHECK(has(refusal([&] { g.add_custom_node("test", "Momentum", {x, two}); }), "one shape"));
    CHECK(has(refusal([&] { hir::register_custom_op("", "Relu", {}); }), "domain"));
    CHECK(has(refusal([&] { plan_steps(g, {x}); }), "Identity"));
    std::string other = file;
    for (size_t at; (at = other.find("SortRows")) != std::string::npos;) other.replace(at, 8, "SortRowz");
    CHECK(has(refusal([&] { hir::Graph::from_onnx(other); }), "SortRowz is in the domain test, which is not supported"));
  }
  {  // a late step computes for itself what depends on inputs only, but not from a state that has been overwritten
    hir::Graph g;
    const int x = g.add_input("x", DType::Float32, {4, 8}), st = g.add_input("st", DType::Float32, {4, 8});
    const int m = g.add_custom_node("test", "Momentum", {st, x}, {Attribute::Float("decay", 0.5)})[0];
    const int xx = g.add_node("Mul", {x, x}), ss = g.add_node("Mul", {st, st});
    const int y = g.add_node("Add", {g.add_node("Sub", {m, xx}), ss});
    const std::vector<GraphStep> plan = plan_steps(g, {m, y});
    CHECK(plan.size() == 3 && plan[0].node < 0 && plan[0].writes == std::vector<int>({ss}) && plan[1].node == 0 && plan[2].reads == std::vector<int>({x, m, ss}));
    const std::map<std::string, Array> feeds = {{"x", normal({4, 8}, 6)}, {"st", normal({4, 8}, 7)}};
    cases.insert(cases.begin(), {"late", g, {m, y}, feeds, {}, evaluate_steps(g, {m, y}, feeds)});
  }
  {  // symbolic sizes: bound before they run
    hir::Graph g;
    const int x = g.add_symbolic_input("x", DType::Float32, {hir::Dim::symbol("N"), hir::Dim(8)});
    const int s = g.add_node("Relu", {g.add_custom_node("test", "SortRows", {x})[0]});
    CHECK(to_string(g.dims(s)) == "[N,8]");
    const hir::Graph b = g.bind({{"N", 3}});
    const std::map<std::string, Array> feeds = {{"x", normal({3, 8}, 4)}};
    cases.push_back({"bound", b, {s}, feeds, {}, evaluate_steps(b, {s}, feeds)});
  }
  {  // fp16 buffers around a custom operator with Float32 ones
    hir::Graph g;
    const int x = g.add_input("x", DType::Float32, {4, 16}), one = g.add_initializer("one", Array::from_doubles(DType::Float32, {}, {1}));
    const int s = g.add_custom_node("test", "SortRows", {g.add_node("Add", {x, one})})[0];
    const int y = g.add_node("Mul", {s, s}, {}, "y");
    std::vector<double> v(64);
    std::mt19937 rng(5);
    for (double& a : v) a = static_cast<int>(rng() % 31) / 8.0 - 2;   // (x + 1)^2 is an fp16 value
    const std::map<std::string, Array> feeds = {{"x", Array::from_doubles(DType::Float32, {4, 16}, v)}};
    cases.push_back({"half", g, {y}, feeds, {{"x", "y"}}, evaluate_steps(g, {y}, feeds)});
  }
  // the product: sizes that are no multiples of a tile or an instruction, more than one copy to shared memory, special values
  const int64_t sizes[][3] = {{1, 1, 1}, {16, 16, 8}, {70, 37, 65}, {33, 150, 130}};
  for (const char* f : {"bf16", "f16", "tf32", "tf32x2"}) {
    hir::Graph g;
    std::vector<int> out;
    std::map<std::string, Array> feeds;
    uint32_t seed = 10;
    for (int k = 0; k < 6; k++) {
      const int64_t *z = sizes[k < 4 ? k : 2], M = z[0], K = z[1], N = z[2];
      const std::string a = "a" + std::to_string(k), b = "b" + std::to_string(k);
      Array A = normal({M, K}, seed++, k == 4 ? 1e-4 : 1.0), B = normal({K, N}, seed++, k == 4 ? 1e-3 : 1.0);   // 4: subnormal fp16
      if (k == 5) {
        A.data[3].f = INFINITY; A.data[2 * 37 + 1].f = NAN; A.data[3 * 37].f = 1e38; A.data[3 * 37 + 1].f = -0.0; B.data[5].f = 3e38;
        for (int64_t i = 0; i < 37; i++) A.data[static_cast<size_t>(5 * 37 + i)].f = 0;
      }
      out.push_back(g.add_custom_node("nfcxx", "TensorCoreMatMul", {g.add_input(a, DType::Float32, {M, K}), g.add_input(b, DType::Float32, {K, N})}, {Attribute::String("format", f)})[0]);
      feeds[a] = A;
      feeds[b] = B;
    }
    cases.push_back({f, g, out, feeds, {}, evaluate_steps(g, out, feeds)});
  }
  {  // the choice of formats: a small network whose layers need more or less
    hir::Graph g;
    const int x = g.add_input("x", DType::Float32, {20, 48});
    const int h = g.add_node("Relu", {g.add_node("MatMul", {x, g.add_initializer("w1", normal({48, 64}, 40))}, {}, "p1")});
    const int y = g.add_node("MatMul", {h, g.add_initializer("w2", normal({64, 10}, 41))}, {}, "p2");
    const std::map<std::string, Array> feeds = {{"x", normal({20, 48}, 42)}};
    std::vector<TensorCoreError> r;
    std::vector<double> worst;
    for (double tol : {1e-9, 3e-6, 1e-3, 1e-1}) {
      r.clear();
      const hir::Graph t = use_tensor_cores(g, {y}, feeds, tol, &r);
      CHECK(r.size() == 2 && r[0].value == "p1" && r[1].value == "p2");
      for (const TensorCoreError& e : r) CHECK(e.chosen == (tol < 1e-8 ? "" : tol < 1e-5 ? "tf32x2" : tol < 1e-2 ? (e.format.at("f16") <= 1e-3 ? "f16" : "tf32") : "f16"));
      const std::vector<Array> a = evaluate_steps(g, {y}, feeds), b = evaluate_steps(t, {y}, feeds);
      double e = 0, top = 0;
      for (size_t i = 0; i < a[0].data.size(); i++) { e = std::max(e, std::fabs(a[0].data[i].f - b[0].data[i].f)); top = std::max(top, std::fabs(a[0].data[i].f)); }
      worst.push_back(e / top);
      if (tol < 1e-8) CHECK(e == 0 && t.to_onnx({y}) == g.to_onnx({y}));
      else cases.push_back({"network, tolerance " + std::to_string(tol), t, {y}, feeds, {}, {}});
    }
    CHECK(worst[1] > 0 && worst[1] < 1e-5 && worst[1] < worst[2] && worst[2] < 5e-3);
    for (const TensorCoreError& e : r) CHECK(e.float32 < 1e-6 && e.format.at("tf32x2") < 3e-6 && e.format.at("tf32") < 1e-3 && e.format.at("bf16") > e.format.at("f16"));
  }
  std::string why, arch;
  if (!cuda_available(&why, &arch)) {
    std::printf("SKIP test_custom's runs: %s\ntest_custom: %d checks, %d failed\n", why.c_str(), checks, failed);
    return failed ? 1 : 0;
  }
  const bool blackwell = arch.compare(0, 5, "sm_12") == 0;   // the model's numbers are Blackwell's
  const bool vulkan = arch == "vulkan";
  if (!blackwell && !vulkan) std::printf("SKIP: the tensor cores of %s are not the model's\n", arch.c_str());
  for (size_t at = 0; at < cases.size(); at += 4) {
    std::vector<std::future<std::shared_ptr<CudaGraph>>> built;
    for (size_t i = at; i < std::min(cases.size(), at + 4); i++)
      built.push_back(std::async(std::launch::async, [&cases, i] { return CudaGraph::compile(cases[i].g, cases[i].out, cases[i].opt); }));
    for (size_t j = 0; j < built.size(); j++) {
      const Case& c = cases[at + j];
      const std::string err = refusal([&] {
        const std::shared_ptr<CudaGraph> m = built[j].get();
        const std::vector<Array> got = m->run(c.feeds);
        for (size_t k = 0; k < c.ref.size(); k++) {
          const int d = different(got[k], c.ref[k]);
          if (at + j >= 4 && !blackwell) continue;
          checks++;
          if (d) { failed++; std::printf("FAIL %s output %zu: %d elements differ\n", c.label.c_str(), k, d); }
        }
        if (c.label == "steps") {   // the state's own buffer as its output: fine for m3's, which nothing else reads, but st is m1's input
          CHECK(m->inputs() == std::vector<std::string>({"x", "st"}) && m->step_us(1).size() == 7);
        }
      });
      if (vulkan && at + j >= 4) { CHECK(has(err, "no tensor cores")); continue; }
      checks++;
      if (!err.empty()) { failed++; std::printf("FAIL %s: %s\n", c.label.c_str(), err.substr(0, 1500).c_str()); }
    }
  }
  {  // the caller's buffers and its own launch: a state updated in its place, and a state that is still read
    static std::shared_ptr<CudaModule> mem = CudaModule::compile({"#include <cuda_runtime.h>\nextern \"C\" int nfcuop_cuda_kernel(int, void* const*, void*) { return 0; }\n", {}, {}, 0, {}, {}, 0});
    static int calls = 0;
    static std::vector<void*> seen;
    calls = 0;
    register_cuda_op("test", "Momentum", [](const CudaNode&) {
      CudaCustom c;
      c.launch = [](void* const* b, void*) { calls++; seen.push_back(b[0]); return b[0] == b[2] && b[4] ? 0 : 1; };
      c.scratch_bytes = 64;
      return c;
    });
    hir::Graph g;
    const int st = g.add_input("st", DType::Float32, {8}), gr = g.add_input("g", DType::Float32, {8});
    const std::vector<int> m = g.add_custom_node("test", "Momentum", {st, gr}, {Attribute::Float("decay", 1)});
    const int after = g.add_custom_node("test", "Momentum", {gr, st}, {Attribute::Float("decay", 1)})[0];
    // a chain of three updates to an output: all in the output's buffer, the first one's copy apart
    int chain = st;
    for (int k = 0; k < 3; k++) chain = g.add_custom_node("test", "Momentum", {chain, gr}, {Attribute::Float("decay", 1)})[0];
    void *s = mem->alloc(32), *d = mem->alloc(32), *t = mem->alloc(32), *u = mem->alloc(32);
    float v[8] = {1, 2, 3, 4, 5, 6, 7, 8}, w[8] = {};
    mem->write(s, v, 32);
    const std::string err = refusal([&] {
      auto one = CudaGraph::compile(g, {m[0]});
      one->run_buffers({s, d}, {s});
      one->run_buffers({s, d}, {t});   // copied, then updated there
      mem->sync();
      mem->read(w, t, 32);
      CHECK(calls == 2 && std::memcmp(v, w, 32) == 0);
      auto two = CudaGraph::compile(g, {m[0], after});
      two->run_buffers({s, d}, {t, u});
      CHECK(has(refusal([&] { two->run_buffers({s, d}, {s, u}); }), "something else reads"));
      CHECK(has(refusal([&] { two->run_buffers({s}, {t, u}); }), "needs 2 inputs"));
      CudaGraphOptions o;
      CudaGraphCache cache;
      o.cache = &cache;
      auto three = CudaGraph::compile(g, {chain}, o), same = CudaGraph::compile(g, {chain}, o);
      seen.clear();
      three->run_buffers({s, d}, {s});
      same->run_buffers({s, d}, {t});
      CHECK(seen == std::vector<void*>({s, s, s, t, t, t}) && cache.modules.size() == 1);
      // ONNX steps through a cache: the same operators with other names, ids and neighbours are one program; anything else is not
      auto f = [&](int extra, double add, bool swap, bool half) {
        hir::Graph q;
        for (int k = 0; k < extra; k++) q.add_input("unused" + std::to_string(k), DType::Float32, {3});
        const std::string pre(1, static_cast<char>('p' + extra));
        const int a = q.add_input(pre + "a", DType::Float32, {4}), b = q.add_input(pre + "b", DType::Float32, {4});
        const int table = q.add_initializer("", Array::from_doubles(DType::Float32, {4}, {add, 1, 2, 3}));
        const int z = q.add_node("Add", {q.add_node("Sub", {swap ? b : a, swap ? a : b}), table}, {}, pre + "z");
        CudaGraphOptions c = o;
        if (half) c.half = {pre + "a"};
        const std::map<std::string, Array> in = {{pre + "a", Array::from_doubles(DType::Float32, {4}, {8, 7, 6, 5})}, {pre + "b", Array::from_doubles(DType::Float32, {4}, {1, 1, 2, 2})}};
        return different(CudaGraph::compile(q, {z}, c)->run(in)[0], evaluate_steps(q, {z}, in)[0]) == 0;
      };
      CHECK(f(0, 0.5, false, false) && cache.steps.size() == 1);
      CHECK(f(2, 0.5, false, false) && cache.steps.size() == 1 && cache.modules.size() == 2);
      CHECK(f(3, 0.5, true, false) && cache.steps.size() == 2);
      CHECK(f(4, 0.25, false, false) && cache.steps.size() == 3);
      CHECK(f(5, 0.5, false, true) && cache.steps.size() == 4);
    });
    checks++;
    if (!err.empty()) { failed++; std::printf("FAIL launch: %s\n", err.c_str()); }
    for (void* p : {s, d, t, u}) mem->free(p);
  }
  std::printf("test_custom: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
