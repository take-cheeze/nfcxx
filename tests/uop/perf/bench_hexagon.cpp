// Packets executed by nfcuop's Hexagon programs under qemu-hexagon (docs/notes/uop-hexagon-measure.md).
//
// qemu-hexagon has no timing model, so this counts what an in-order VLIW core issues: every packet of every translation block
// executed (qemu -d in_asm,exec,nochain: each `IN:` block lists its packets, each `Trace` line is one execution of a block). That is a
// cycle count without stalls (no cache misses, no HVX resource or latency stalls), so it measures instruction selection, vectorization
// and VLIW packing, not memory. Each variant is also run without logging and compared with the interpreter bit for bit.
//
//   NFCUOP_HEXAGON_QEMU=build/hexagon/qemu/usr/bin/qemu-hexagon-static NFCUOP_HEXAGON_CC=clang-18 bench_hexagon [quick]
//
// Variants: scalar (scripts/uopgen --no-vector), hvx (render_hexagon), scripts/uopgen --tile=2|4 where it tiles something, and
// scripts/uopgen --prefetch (its cost only: qemu has no cache).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <unistd.h>
#include <vector>

#include "nfcuop_cgen.hpp"
#include "nfcuop_np.hpp"

using namespace nfcuop;

static const DType i32 = DType::Int32;

struct Case {
  std::string name;
  std::vector<const UOp*> roots;
  std::map<std::string, Array> env;
  double work;            // multiply-adds (matmuls) or output elements
  const char* unit;
};

static Array ints(const Shape& s, unsigned seed) {
  Array a;
  a.dtype = i32;
  a.shape = s;
  unsigned long long x = seed;
  for (int64_t k = 0; k < numel(s); k++) {
    x = x * 6364136223846793005ull + 1442695040888963407ull;
    a.data.push_back(Scalar::from_int(i32, static_cast<int64_t>((x >> 33) % 201) - 100));
  }
  return a;
}

static Array int8s(const Shape& s, unsigned seed) {
  Array a;
  a.dtype = DType::Int8;
  a.shape = s;
  unsigned long long x = seed;
  for (int64_t k = 0; k < numel(s); k++) {
    x = x * 6364136223846793005ull + 1442695040888963407ull;
    a.data.push_back(Scalar::from_int(DType::Int8, static_cast<int64_t>((x >> 33) % 256) - 128));
  }
  return a;
}

static const UOp* matmul(Graph& g, const UOp* a, const UOp* b) {
  const int64_t m = a->shape[0], k = a->shape[1], n = b->shape[1];
  const UOp* p = g.mul(g.expand(g.reshape(a, {m, k, 1}), {m, k, n}), g.expand(g.reshape(b, {1, k, n}), {m, k, n}));
  return g.reshape(g.reduce_sum(p, {1}), {m, n});
}

// packets executed, from a qemu -d in_asm,exec,nochain log
static double packets(const std::string& log) {
  std::ifstream f(log);
  std::map<unsigned long long, int> block;   // pc -> packets of its translation block
  std::map<unsigned long long, double> runs;
  std::string line;
  bool in = false, first = false;
  unsigned long long pc = 0;
  int n = 0;
  auto close = [&] { if (in) block[pc] = n; in = false; };
  while (std::getline(f, line)) {
    if (line.compare(0, 3, "IN:") == 0) { close(); in = true; first = true; n = 0; continue; }
    if (in && line.compare(0, 2, "0x") == 0) {
      if (first) { pc = std::stoull(line.substr(2, 8), nullptr, 16); first = false; }
      if (line.find('{') != std::string::npos) n++;
      continue;
    }
    if (line.compare(0, 6, "Trace ") == 0) {
      close();
      const size_t a = line.find('/');   // [cs_base/pc/flags/...]
      if (a != std::string::npos) runs[std::stoull(line.substr(a + 1, line.find('/', a + 1) - a - 1), nullptr, 16)] += 1;
    } else if (in && line.empty()) {
      close();
    }
  }
  close();
  double total = 0;
  for (const auto& kv : runs) {
    auto it = block.find(kv.first);
    if (it == block.end()) { std::fprintf(stderr, "bench_hexagon: no block at 0x%llx\n", kv.first); std::exit(2); }
    total += kv.second * it->second;
  }
  return total;
}

int main(int argc, char** argv) {
  const bool quick = argc > 1 && std::string(argv[1]) == "quick";
  HexagonToolchain tc = HexagonToolchain::from_env();
  if (tc.qemu.empty()) { std::printf("bench_hexagon: set NFCUOP_HEXAGON_QEMU\n"); return 2; }
  const char* root = std::getenv("NFCXX_ROOT");
  const std::string script = std::string(root && *root ? root : ".") + "/scripts/uopgen/uopgen.rb";
  static Graph g;
  std::vector<Case> cases;
  {
    const int64_t M = 16, K = 128, N = quick ? 128 : 256;
    const UOp* a = g.var("a", i32, {M, K});
    const UOp* b = g.var("b", i32, {K, N});
    cases.push_back({"matmul [16,128]@[128," + std::to_string(N) + "]", {matmul(g, a, b)}, {{"a", ints({M, K}, 1)}, {"b", ints({K, N}, 2)}},
                     static_cast<double>(M * K * N), "MAC"});
  }
  {
    // int8 operands, int32 products and sums (a quantized model's MatMulInteger)
    const int64_t M = 16, K = 128, N = quick ? 128 : 256;
    const UOp* a = g.var("qa", DType::Int8, {M, K});
    const UOp* b = g.var("qb", DType::Int8, {K, N});
    cases.push_back({"int8 matmul [16,128]@[128," + std::to_string(N) + "]", {matmul(g, g.cast(a, i32), g.cast(b, i32))},
                     {{"qa", int8s({M, K}, 11)}, {"qb", int8s({K, N}, 12)}}, static_cast<double>(M * K * N), "MAC"});
  }
  {
    using namespace nfcuop::np;
    static Session np;
    const int64_t N = quick ? 128 : 256;
    Tensor x = np.placeholder("x", {16, 128}, i32);
    Tensor w = np.placeholder("w", {128, N}, i32);
    Tensor bias = np.placeholder("bias", {N}, i32);
    cases.push_back({"numpy relu(x@w+bias) [16,128]@[128," + std::to_string(N) + "]", {np.lower(relu(matmul(x, w) + bias)).uop()},
                     {{"x", ints({16, 128}, 3)}, {"w", ints({128, N}, 4)}, {"bias", ints({N}, 5)}}, 16.0 * 128 * N, "MAC"});
  }
  {
    const int64_t R = quick ? 16 : 64, C = 1000;   // 31 vectors and a tail of 8 per row
    const UOp* a = g.var("p", i32, {R, C});
    const UOp* b = g.var("q", i32, {R, C});
    const UOp* c = g.var("r", i32, {C});
    const UOp* y = g.max(g.add(g.mul(a, b), g.expand(g.reshape(c, {1, C}), {R, C})), g.iconst(i32, 0, {R, C}));
    cases.push_back({"relu(p*q+r) [" + std::to_string(R) + ",1000]", {y}, {{"p", ints({R, C}, 6)}, {"q", ints({R, C}, 7)}, {"r", ints({C}, 8)}},
                     static_cast<double>(R * C), "element"});
  }
  {
    const int64_t R = quick ? 32 : 128, C = 512;
    const UOp* a = g.var("s", i32, {R, C});
    cases.push_back({"column sums [" + std::to_string(R) + ",512] -> [512]", {g.reshape(g.reduce_sum(a, {0}), {C})}, {{"s", ints({R, C}, 9)}},
                     static_cast<double>(R * C), "input element"});
  }
  const char* tmp = std::getenv("TMPDIR");
  const std::string log = std::string(tmp && *tmp ? tmp : "/tmp") + "/bench_hexagon-" + std::to_string(getpid()) + ".log";
  HexagonToolchain logging = tc;
  logging.qemu = tc.qemu + " -d in_asm,exec,nochain -D " + log;
  int bad = 0;
  std::printf("%-44s %-10s %14s %10s %9s %8s\n", "case", "variant", "packets", "per unit", "vs scalar", "hvx/all");
  for (const Case& c : cases) {
    std::vector<Array> want;
    for (const UOp* r : c.roots) want.push_back(evaluate_array(r, c.env));
    std::vector<std::pair<std::string, CProgram>> variants;
    variants.push_back({"scalar", render_script(c.roots, script, ScriptOptions{"hexagon", {"--no-vector"}})});
    variants.push_back({"hvx", render_hexagon(c.roots)});
    for (int t : {2, 4}) {
      CProgram p = render_script(c.roots, script, ScriptOptions{"hexagon", {"--tile=" + std::to_string(t)}});
      bool tiled = false;
      for (const std::string& k : p.kernel_names) tiled = tiled || k.find("[tile ") != std::string::npos;
      if (tiled) variants.push_back({"tile " + std::to_string(t), p});
    }
    {
      // int8 matmuls in vrmpy (scripts/uopgen's default; render_hexagon keeps them scalar)
      CProgram p = render_script(c.roots, script, ScriptOptions{"hexagon", {}});
      if (p.source.find("nfc_vrmpybus_acc(vacc") != std::string::npos) variants.push_back({"vrmpy", p});
    }
    {
      // double-buffered copies (--overlap=dma): under qemu the copies are memcpy calls, counted in full; on a device the DMA engine
      // would do them beside the compute
      CProgram p = render_script(c.roots, script, ScriptOptions{"hexagon", {"--overlap=dma"}});
      if (p.source.find("nfc_dma_start(nfc_dma") != std::string::npos) variants.push_back({"dma", p});
    }
    {
      // l2fetch one outer iteration ahead: qemu has no cache, so this measures only what the prefetches cost in packets
      CProgram p = render_script(c.roots, script, ScriptOptions{"hexagon", {"--prefetch"}});
      if (p.source.find("nfc_l2fetch(&") != std::string::npos) variants.push_back({"prefetch", p});
    }
    double scalar = 0;
    for (const auto& v : variants) {
      auto m = HexagonModule::build(v.second, tc);
      std::vector<Array> got = m->run(c.env);
      for (size_t k = 0; k < want.size(); k++)
        if (got[k].data != want[k].data) { std::printf("FAIL %s %s: output %zu differs from the interpreter\n", c.name.c_str(), v.first.c_str(), k); bad++; }
      auto ml = HexagonModule::build(v.second, logging);
      (void)ml->run(c.env);
      const double p = packets(log);
      unlink(log.c_str());
      if (v.first == "scalar") scalar = p;
      std::printf("%-44s %-10s %14.0f %10.3f %8.2fx %4d/%-3d\n", c.name.c_str(), v.first.c_str(), p, p / c.work, scalar / p, v.second.vector_kernels,
                  v.second.kernels);
    }
    std::printf("%-44s (per unit: packets per %s; the harness's I/O is included)\n", "", c.unit);
  }
  // the harness alone: a program that copies one element
  {
    const UOp* one = g.var("one", i32, {1});
    auto m = HexagonModule::build(render_hexagon({g.neg(one)}), logging);
    (void)m->run({{"one", ints({1}, 10)}});
    std::printf("harness and a one-element program: %.0f packets\n", packets(log));
    unlink(log.c_str());
  }
  std::printf("%s\n", bad ? "bench_hexagon: FAILED" : "bench_hexagon: every variant equals the interpreter");
  return bad ? 1 : 0;
}
