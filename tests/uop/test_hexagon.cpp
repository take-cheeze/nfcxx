// nfcuop Hexagon rendering (render_hexagon in nfcuop_cgen.hpp, docs/notes/uop-hexagon.md): which loop nests run in HVX vectors,
// and that the program computes exactly what the interpreter computes.
//   - structure: the vector and scalar loop nests of hand-written graphs, and the refusals.
//   - host: the Hexagon source compiled for the host ($NFCUOP_CC or cc; its vectors are GCC vector extensions) through CModule and
//     compared with the interpreter bit for bit, on random Int32 graphs whose innermost dimension has a vector part and a tail,
//     matmuls, and scalar graphs of the other dtypes.
//   - hexagon: when clang has the Hexagon target and build/hexagon/rt.s exists (scripts/setup-hexagon-rt.sh), the same programs
//     built by HexagonModule, with HVX instructions in their assembly; run under qemu-hexagon and compared with the interpreter
//     when $NFCUOP_HEXAGON_QEMU names one. Each part that cannot run here prints SKIP.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "nfcuop_cgen.hpp"
#include "nfcuop_np.hpp"

using namespace nfcuop;

static int checks = 0, failed = 0;
#define CHECK(cond)                                                        \
  do {                                                                     \
    checks++;                                                              \
    if (!(cond)) { failed++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
  } while (0)
#define CHECK_THROWS(expr)                                                 \
  do {                                                                     \
    checks++;                                                              \
    bool threw_ = false;                                                   \
    try { (void)(expr); } catch (const Error&) { threw_ = true; }          \
    if (!threw_) { failed++; std::printf("FAIL %s:%d: no Error from %s\n", __FILE__, __LINE__, #expr); } \
  } while (0)

static const DType f32 = DType::Float32, f64 = DType::Float64, i32 = DType::Int32, i64 = DType::Int64;

using Env = std::map<std::string, Array>;

static bool same(const Scalar& a, const Scalar& b) {
  if (is_float(a.dtype) && is_float(b.dtype) && std::isnan(a.f) && std::isnan(b.f)) return a.dtype == b.dtype;
  return a == b;
}
static bool same(const Array& a, const Array& b) {
  if (a.dtype != b.dtype || a.shape != b.shape || a.data.size() != b.data.size()) return false;
  for (size_t k = 0; k < a.data.size(); k++) if (!same(a.data[k], b.data[k])) return false;
  return true;
}

struct Rng {
  unsigned long long seed;
  unsigned operator()(unsigned n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return static_cast<unsigned>((seed >> 33) % n); }
};

// One batch: graphs rendered as one Hexagon program, with the inputs to run it on.
struct Batch {
  std::string label;
  std::vector<const UOp*> roots;
  std::vector<Env> envs;
  CProgram prog;
};
static std::vector<Batch> batches;

static bool has(const CProgram& p, const std::string& kernel_prefix, bool vector) {
  for (const std::string& k : p.kernel_names)
    if (k.compare(0, kernel_prefix.size(), kernel_prefix) == 0 && (k.find("[hvx]") != std::string::npos) == vector) return true;
  return false;
}

// a matmul of a [m, k] and b [k, n] as the numpy layer builds it: a product over [m, k, n] summed over k
static const UOp* matmul(Graph& g, const UOp* a, const UOp* b) {
  const int64_t m = a->shape[0], k = a->shape[1], n = b->shape[1];
  const UOp* p = g.mul(g.expand(g.reshape(a, {m, k, 1}), {m, k, n}), g.expand(g.reshape(b, {1, k, n}), {m, k, n}));
  return g.reshape(g.reduce_sum(p, {1}), {m, n});
}

static void structure() {
  Graph g;
  const UOp* x = g.var("x", i32, {4, 100});
  const UOp* y = g.var("y", i32, {100});
  const UOp* yx = g.expand(g.reshape(y, {1, 100}), {4, 100});
  // an elementwise chain: one loop nest, in vectors, with a scalar tail (100 = 3 * 32 + 4)
  CProgram p = render_hexagon({g.where(g.cmplt(x, yx), g.add(g.mul(x, yx), g.iconst(i32, 3, {4, 100})), g.max(x, yx))});
  CHECK(p.target == "hexagon" && p.kernels == 1 && p.vector_kernels == 1 && !p.dynamic);
  CHECK(p.source.find("nfc_vld(") != std::string::npos && p.source.find("j + 32 <= 100") != std::string::npos);
  CHECK(p.source.find("malloc(") == std::string::npos && p.source.find("math.h") == std::string::npos);
  // a transpose reads along the lanes with a stride: scalar
  const UOp* sq = g.var("sq", i32, {64, 64});
  p = render_hexagon({g.add(g.permute(sq, {1, 0}), sq)});
  CHECK(p.kernels == 1 && p.vector_kernels == 0);
  // the same rows read twice: vectors
  p = render_hexagon({g.add(g.flip(sq, {0}), g.shrink(g.pad(sq, {1, 0}, {0, 0}), {0, 0}, {64, 64}))});
  CHECK(p.vector_kernels == 1);
  // a flip or a pad along the lanes: scalar
  CHECK(render_hexagon({g.flip(sq, {1})}).vector_kernels == 0);
  CHECK(render_hexagon({g.shrink(g.pad(sq, {0, 1}, {0, 0}), {0, 0}, {64, 64})}).vector_kernels == 0);
  // too few lanes, or another dtype: scalar
  CHECK(render_hexagon({g.add(g.var("short", i32, {8, 31}), g.var("short", i32, {8, 31}))}).vector_kernels == 0);
  const UOp* f = g.var("f", f32, {4, 100});
  CHECK(render_hexagon({g.add(f, f)}).vector_kernels == 0);
  CHECK(render_hexagon({g.cmplt(x, yx)}).vector_kernels == 0);   // a Bool result is stored as bytes
  // a matmul: the reduction over k keeps a vector accumulator along n
  p = render_hexagon({matmul(g, g.var("a", i32, {8, 48}), g.var("b", i32, {48, 40}))});
  CHECK(has(p, "REDUCE_SUM int32", true));
  CHECK(p.source.find("nfc_vi32 vacc = nfc_vsplat(0)") != std::string::npos);
  // a reduction along the lanes: scalar
  CHECK(!has(render_hexagon({g.reduce_sum(x, {1})}), "REDUCE_SUM", true));
  // a reshape that keeps the last dimension keeps its lanes; one that merges into it does not
  const UOp* x3 = g.var("x3", i32, {3, 4, 70});
  CHECK(render_hexagon({g.add(g.reshape(x3, {12, 70}), g.reshape(x3, {12, 70}))}).vector_kernels == 1);
  CHECK(render_hexagon({g.add(g.reshape(g.permute(x3, {1, 0, 2}), {12, 70}), g.iconst(i32, 1, {12, 70}))}).vector_kernels == 1);
  CHECK(render_hexagon({g.add(g.reshape(x3, {3, 280}), g.reshape(x3, {3, 280}))}).vector_kernels == 0);
  // the static arena
  p = render_hexagon({g.add(g.reduce_max(x, {0}), g.reduce_sum(x, {0}))});
  CHECK(p.temporaries == 2 && p.source.find("static uint8_t nfc_arena[") != std::string::npos);
  // libm: only Sqrt (the Hexagon helper); the others are refused
  CHECK(render_hexagon({g.sqrt(f)}).source.find("nfc_sqrt(") != std::string::npos);
  CHECK_THROWS(render_hexagon({g.exp2(f)}));
  CHECK_THROWS(render_hexagon({g.sin(f)}));
  CHECK_THROWS(render_hexagon({g.atan2(f, f)}));
}

static Array ints(const Shape& shape, Rng& rnd, bool edges) {
  Array a;
  a.dtype = i32;
  a.shape = shape;
  const int64_t special[] = {INT32_MIN, INT32_MAX, -1, 0, 1, 65536, -65537};
  for (int64_t k = 0; k < numel(shape); k++)
    a.data.push_back(Scalar::from_int(i32, edges && rnd(4) == 0 ? special[rnd(7)] : static_cast<int64_t>(rnd(19)) - 9));
  return a;
}

// Random Int32 graphs on a [3, 4, 70] input and a [70] input: most loop nests have a vector part (two vectors of 32) and a tail of
// 6, some do not (a lane that moves with a stride, a flip or pad along the lanes, a reduction along them).
static void random_int_graphs() {
  static Graph g;
  Rng rnd{2026};
  const UOp* a = g.var("a", i32, {3, 4, 70});
  const UOp* b = g.var("b", i32, {70});
  Batch batch{"random int graphs", {}, {}, {}};
  for (int t = 0; t < 120; t++) {
    const UOp* e = a;
    for (int step = 0; step < 6; step++) {
      const Shape s = e->shape;
      const size_t r = s.size();
      Shape q(r, 1);
      q.back() = 70;
      const UOp* bb = s.back() == 70 ? g.expand(g.reshape(b, q), s) : g.iconst(i32, 5, s);   // b along the last dimension
      switch (rnd(16)) {
        case 0: e = g.add(e, bb); break;
        case 1: e = g.sub(bb, e); break;
        case 2: e = g.mul(e, rnd(2) ? bb : e); break;
        case 3: e = g.max(e, bb); break;
        case 4: e = rnd(3) == 0 ? g.bxor(e, bb) : rnd(2) ? g.band(e, bb) : g.bor(e, bb); break;
        case 5: e = g.neg(e); break;
        case 6: e = g.where(rnd(2) ? g.cmplt(e, bb) : g.cmpne(e, bb), e, g.neg(e)); break;
        case 7: e = g.add(e, g.cast(g.cmplt(bb, e), i32)); break;
        case 8: if (r > 1) { Shape ax{static_cast<int64_t>(rnd(static_cast<unsigned>(r - 1)))}; e = g.expand(rnd(2) ? g.reduce_sum(e, ax) : g.reduce_max(e, ax), s); } break;
        case 9: { Shape lo(r, 0), hi = s; size_t ax = rnd(static_cast<unsigned>(r)); if (s[ax] > 1) lo[ax] = 1; e = g.shrink(e, lo, hi); break; }
        case 10: { Shape z(r, 0), p = z; p[rnd(static_cast<unsigned>(r))] = 1; e = g.shrink(g.pad(e, z, p), z, s); break; }
        case 11: e = g.flip(e, {static_cast<int64_t>(rnd(static_cast<unsigned>(r)))}); break;
        case 12: if (r == 3) e = g.permute(e, {1, 0, 2}); else if (r == 2 && rnd(4) == 0) e = g.permute(e, {1, 0}); break;
        case 13: if (r == 3) e = g.reshape(e, {s[0] * s[1], s[2]}); else if (r == 2) e = g.reshape(e, {1, s[0], s[1]}); break;
        case 14: e = g.reshape(e, {numel(s)}); break;
        default: { Shape ax{static_cast<int64_t>(r - 1)}; e = g.expand(g.reduce_sum(e, ax), s); break; }   // along the lanes
      }
    }
    batch.roots.push_back(e);
  }
  for (int t = 0; t < 6; t++) batch.envs.push_back(Env{{"a", ints({3, 4, 70}, rnd, t >= 3)}, {"b", ints({70}, rnd, t >= 3)}});
  batch.prog = render_hexagon(batch.roots);
  std::printf("  random int graphs: %d loop nests, %d in vectors\n", batch.prog.kernels, batch.prog.vector_kernels);
  CHECK(batch.prog.vector_kernels > batch.prog.kernels / 3 && batch.prog.vector_kernels < batch.prog.kernels);
  batches.push_back(batch);
}

static void matmuls() {
  static Graph g;
  Rng rnd{99};
  Batch batch{"matmuls", {}, {}, {}};
  const UOp* a = g.var("a", i32, {5, 40});
  const UOp* b = g.var("b", i32, {40, 70});
  const UOp* c = g.var("c", i32, {70, 33});
  const UOp* ab = matmul(g, a, b);
  batch.roots = {ab, matmul(g, ab, c), g.max(matmul(g, a, b), g.iconst(i32, 0, {5, 70}))};   // the second relu(a @ b) shares the matmul
  for (int t = 0; t < 4; t++) batch.envs.push_back(Env{{"a", ints({5, 40}, rnd, t >= 2)}, {"b", ints({40, 70}, rnd, t >= 2)}, {"c", ints({70, 33}, rnd, t >= 2)}});
  batch.prog = render_hexagon(batch.roots);
  CHECK(has(batch.prog, "REDUCE_SUM int32", true));
  batches.push_back(batch);
  // the numpy layer's matmul, with a bias and a relu
  using namespace nfcuop::np;
  static Session np;
  Tensor x = np.placeholder("x", {6, 64}, i32);
  Tensor w = np.placeholder("w", {64, 48}, i32);
  Tensor bias = np.placeholder("bias", {48}, i32);
  Tensor y = relu(matmul(x, w) + bias);
  Batch nb{"numpy matmul", {np.lower(y).uop()}, {}, {}};
  for (int t = 0; t < 3; t++) nb.envs.push_back(Env{{"x", ints({6, 64}, rnd, t == 2)}, {"w", ints({64, 48}, rnd, t == 2)}, {"bias", ints({48}, rnd, false)}});
  nb.prog = render_hexagon(nb.roots);
  CHECK(nb.prog.vector_kernels >= 1);
  batches.push_back(nb);
}

// Int8 (quantized) data: values over the whole range, or only the extremes.
static Array int8s(const Shape& shape, Rng& rnd, bool edges) {
  Array a;
  a.dtype = DType::Int8;
  a.shape = shape;
  const int64_t special[] = {-128, 127, -127, -1, 0, 1};
  for (int64_t k = 0; k < numel(shape); k++)
    a.data.push_back(Scalar::from_int(DType::Int8, edges && rnd(2) == 0 ? special[rnd(6)] : static_cast<int64_t>(rnd(256)) - 128));
  return a;
}

// Int8 matmuls (int8 operands, int32 products and sums: what a quantized model's MatMulInteger lowers to), and int8 arithmetic.
// render_hexagon keeps the int8 parts scalar; scripts/uopgen renders the matmuls whose B rows are contiguous with vrmpy
// (docs/notes/uop-hexagon-measure.md). Both run against the interpreter like the other batches; the script's programs join them
// in script_runs.
static const DType i8 = DType::Int8;
static std::vector<Batch> int8_batches;

static void int8_graphs() {
  static Graph g;
  Rng rnd{8};
  auto mm = [&](const UOp* a, const UOp* b, bool cast_first) {   // cast, then the numpy matmul; or the movements on int8, then cast
    const int64_t m = a->shape[0], k = a->shape[1], n = b->shape[1];
    if (cast_first) return matmul(g, g.cast(a, i32), g.cast(b, i32));
    const UOp* p = g.mul(g.cast(g.expand(g.reshape(a, {m, k, 1}), {m, k, n}), i32), g.cast(g.expand(g.reshape(b, {1, k, n}), {m, k, n}), i32));
    return g.reshape(g.reduce_sum(p, {1}), {m, n});
  };
  {
    const UOp* a = g.var("qa", i8, {6, 64});
    const UOp* b = g.var("qb", i8, {64, 100});   // 3 vectors of 32 and a tail of 4
    const UOp* w = g.var("qw", i8, {40, 64});    // a weight stored [N, K]: B = w^T, its rows are not contiguous (no vrmpy)
    const UOp* c = g.var("qc", i8, {6, 30});
    const UOp* d = g.var("qd", i8, {30, 64});    // K = 30 is not a multiple of 4 (no vrmpy)
    const UOp* e = g.var("qe", i8, {6, 65});     // A = e[:, 1:]: its words are not 4-byte aligned (vrmpy, loads without the hint)
    Batch batch{"int8 matmuls", {}, {}, {}};
    batch.roots = {mm(a, b, true), mm(a, b, false), g.max(mm(a, g.permute(w, {1, 0}), true), g.iconst(i32, 0, {6, 40})), mm(c, d, true),
                   g.add(mm(a, b, true), g.cast(g.expand(g.reshape(g.var("qbias", i8, {100}), {1, 100}), {6, 100}), i32)),
                   mm(g.shrink(e, {0, 1}, {6, 65}), b, true)};
    for (int t = 0; t < 4; t++)
      batch.envs.push_back(Env{{"qa", int8s({6, 64}, rnd, t >= 2)}, {"qb", int8s({64, 100}, rnd, t >= 2)}, {"qw", int8s({40, 64}, rnd, t >= 2)},
                               {"qc", int8s({6, 30}, rnd, t >= 2)}, {"qd", int8s({30, 64}, rnd, t >= 2)}, {"qbias", int8s({100}, rnd, t >= 2)},
                               {"qe", int8s({6, 65}, rnd, t >= 2)}});
    batch.prog = render_hexagon(batch.roots);
    int8_batches.push_back(batch);
    batches.push_back(batch);
  }
  {
    // int8 arithmetic: wrapping, division, shifts, conversions from float (saturating) and from int32 (wrapping)
    const UOp* x = g.var("x8", i8, {4, 40});
    const UOp* y = g.var("y8", i8, {4, 40});
    const UOp* f = g.var("f8", f32, {4, 40});
    const UOp* n = g.var("n8", i32, {4, 40});
    const UOp* nz = g.where(g.cmpne(y, g.iconst(i8, 0, {4, 40})), y, g.iconst(i8, 3, {4, 40}));
    const UOp* sh = g.cast(g.band(g.cast(y, i32), g.iconst(i32, 15, {4, 40})), i8);
    Batch batch{"int8 arithmetic", {}, {}, {}};
    batch.roots = {g.add(x, y), g.mul(x, y), g.neg(x), g.sub(x, y), g.max(x, y), g.idiv(x, nz), g.mod(x, nz), g.shl(x, sh), g.shr(x, sh),
                   g.cast(f, i8), g.cast(n, i8), g.cast(x, f32), g.reduce_sum(x, {1}), g.cmplt(x, y), g.bxor(x, y)};
    for (int t = 0; t < 3; t++) {
      Array fa;
      fa.dtype = f32;
      fa.shape = {4, 40};
      for (int k = 0; k < 160; k++) fa.data.push_back(Scalar::from_double(f32, (static_cast<double>(rnd(2001)) - 1000.0) / 3.0));
      batch.envs.push_back(Env{{"x8", int8s({4, 40}, rnd, t >= 1)}, {"y8", int8s({4, 40}, rnd, t >= 1)}, {"f8", fa}, {"n8", ints({4, 40}, rnd, t >= 1)}});
    }
    batch.prog = render_hexagon(batch.roots);
    int8_batches.push_back(batch);
    batches.push_back(batch);
  }
  {
    // a quantized model's operators (hir, nfcuop_lower.cpp): MatMulInteger lowers to the plain int8 matmul, QLinearMatMul to it plus
    // the zero points' corrections and the requantization, and a QuantizeLinear feeds another MatMulInteger. The first two reach the
    // script's vrmpy (script_runs counts them); all three run against the interpreter like the other batches
    static hir::Graph hg;
    static ut::Session us;
    using hir::Attribute;
    const int a = hg.add_input("ha", i8, {6, 64}), b = hg.add_input("hb", i8, {64, 100}), a2 = hg.add_input("ha2", i8, {6, 64});
    const int x = hg.add_input("hx", f32, {6, 64});
    auto F = [&](double v) { return hg.add_initializer("", Array::from_doubles(f32, {}, {v})); };
    auto Z = [&](double v) { return hg.add_initializer("", Array::from_doubles(i8, {}, {v})); };
    const int mi = hg.add_node("MatMulInteger", {a, b});
    const int ql = hg.add_node("QLinearMatMul", {a2, F(0.02), Z(7), b, F(0.0125), Z(-3), F(0.7), Z(-5)});
    const int xq = hg.add_node("QuantizeLinear", {x, F(0.01), Z(0)});
    const int mx = hg.add_node("MatMulInteger", {xq, b, hg.add_input("hza", i8, {}), -1});
    hir::Lowerer low(hg, us);
    Batch batch{"int8 quantized operators (hir)", {}, {}, {}};
    for (int v : {mi, ql, mx}) batch.roots.push_back(low.get(v).uop());
    for (int t = 0; t < 3; t++) {
      Array xa;
      xa.dtype = f32;
      xa.shape = {6, 64};
      for (int k = 0; k < 6 * 64; k++) xa.data.push_back(Scalar::from_double(f32, (static_cast<double>(rnd(4001)) - 2000.0) / 1000.0));
      batch.envs.push_back(Env{{"ha", int8s({6, 64}, rnd, t >= 1)}, {"hb", int8s({64, 100}, rnd, t >= 1)}, {"ha2", int8s({6, 64}, rnd, t >= 1)},
                               {"hx", xa}, {"hza", int8s({}, rnd, t >= 1)}});
    }
    batch.prog = render_hexagon(batch.roots);
    int8_batches.push_back(batch);
    batches.push_back(batch);
  }
  // the interpreter's int8: wrapping and numpy's shift rule at width 8
  CHECK(eval_op(Op::Add, i8, {Scalar::from_int(i8, 100), Scalar::from_int(i8, 100)}).i == -56);
  CHECK(eval_op(Op::IDiv, i8, {Scalar::from_int(i8, -128), Scalar::from_int(i8, -1)}).i == -128);
  CHECK(eval_op(Op::Shl, i8, {Scalar::from_int(i8, 1), Scalar::from_int(i8, 7)}).i == -128);
  CHECK(eval_op(Op::Shl, i8, {Scalar::from_int(i8, 1), Scalar::from_int(i8, 8)}).i == 0);
  CHECK(eval_op(Op::Shr, i8, {Scalar::from_int(i8, -100), Scalar::from_int(i8, 9)}).i == -1);
  CHECK(Scalar::from_double(i8, 300.5).i == 127 && Scalar::from_double(i8, -1e9).i == -128 && Scalar::from_double(i8, -3.9).i == -3);
  CHECK(Scalar::from_int(i8, 255).i == -1 && std::string(name(i8)) == "int8");
}

// The scalar code of the other dtypes: on Hexagon these need the division and square root helpers of rt.s.
static void scalar_dtypes() {
  static Graph g;
  Rng rnd{5};
  const UOp* f = g.var("f", f32, {3, 5});
  const UOp* d = g.var("d", f64, {3, 5});
  const UOp* l = g.var("l", i64, {3, 5});
  const UOp* n = g.var("n", i32, {3, 5});
  Batch batch{"scalar dtypes", {}, {}, {}};
  batch.roots = {g.fdiv(f, g.add(f, g.fconst(f32, 0.75, {3, 5}))), g.sqrt(g.max(f, g.fconst(f32, 0, {3, 5}))), g.fdiv(d, g.fconst(f64, 3, {3, 5})),
                 g.sqrt(g.max(d, g.fconst(f64, 0, {3, 5}))), g.idiv(l, g.iconst(i64, -7, {3, 5})), g.mod(l, g.iconst(i64, 5, {3, 5})),
                 g.idiv(n, g.add(n, g.iconst(i32, 10, {3, 5}))), g.mod(g.mul(n, n), g.iconst(i32, 3, {3, 5})), g.cast(g.mul(f, f), i32),
                 g.cast(d, i64), g.reduce_sum(f, {1}), g.cast(l, f64)};
  for (int t = 0; t < 3; t++) {
    Env env;
    for (const char* name : {"f", "d"}) {
      Array arr;
      arr.dtype = name[0] == 'f' ? f32 : f64;
      arr.shape = {3, 5};
      for (int k = 0; k < 15; k++) arr.data.push_back(Scalar::from_double(arr.dtype, (static_cast<double>(rnd(20001)) - 10000) / 37.0));
      env[name] = arr;
    }
    Array la;
    la.dtype = i64;
    la.shape = {3, 5};
    for (int k = 0; k < 15; k++) la.data.push_back(Scalar::from_int(i64, (static_cast<int64_t>(rnd(2000001)) - 1000000) * 9973));
    env["l"] = la;
    env["n"] = ints({3, 5}, rnd, false);
    batch.envs.push_back(env);
  }
  batch.prog = render_hexagon(batch.roots);
  CHECK(batch.prog.vector_kernels == 0);
  batches.push_back(batch);
}

static void compare(const Batch& b, const std::vector<Array>& got, const Env& env, const char* where) {
  for (size_t k = 0; k < b.roots.size(); k++) {
    const Array want = evaluate_array(b.roots[k], env);
    checks++;
    if (!same(want, got[k])) {
      failed++;
      std::printf("FAIL %s, %s: output %zu differs from the interpreter\n%s", b.label.c_str(), where, k, dump(b.roots[k]).c_str());
    }
  }
}

// ---- the kernel generator as a script (scripts/uopgen, docs/notes/uop-kernel-script.md) ----

// the first line where two sources differ, for the failure message
static std::string first_difference(const std::string& a, const std::string& b) {
  size_t k = 0, line = 1;
  while (k < a.size() && k < b.size() && a[k] == b[k]) if (a[k++] == '\n') line++;
  auto at = [&](const std::string& s) { size_t st = s.rfind('\n', k ? k - 1 : 0); st = st == std::string::npos ? 0 : st + 1; return s.substr(st, s.find('\n', k) - st); };
  return "line " + std::to_string(line) + ":\n    library: " + at(a) + "\n    uopgen:  " + at(b);
}

// inserted after the first line of a --dma=udma program that runs on the host or under qemu: the model of the DMA engine
static const char* const kUdmaModel = "#define NFC_UDMA_MODEL 1   /* tests/uop/test_hexagon.cpp: qemu-hexagon cannot run dmstart */\n";
// and after the first line of a --vtcm program: no VTCM on the host or under qemu, so a static array stands in for it
static const char* const kVtcmTest = "#define NFC_VTCM_TEST 1   /* tests/uop/test_hexagon.cpp: a static array as the VTCM */\n";

static std::string after_first_line(const std::string& s) {
  const size_t nl = s.find('\n');
  return nl == std::string::npos ? std::string() : s.substr(nl + 1);
}

// scripts/uopgen/uopgen.rb writes what the library writes (but for its first line, a comment), for both targets; its register tiling
// (--tile) gives new programs, which join the batches, so the host and Hexagon runs below check them against the interpreter too.
static void script_runs() {
  const char* root = std::getenv("NFCXX_ROOT");
  const std::string script = std::string(root && *root ? root : ".") + "/scripts/uopgen/uopgen.rb";
  if (!std::ifstream(script)) { std::printf("SKIP uopgen: no %s\n", script.c_str()); return; }
  const char* ruby = std::getenv("NFCUOP_RUBY");
  if (std::system((std::string(ruby && *ruby ? ruby : "ruby") + " -e 1 > /dev/null 2>&1").c_str()) != 0) { std::printf("SKIP uopgen: no ruby\n"); return; }
  const size_t n = batches.size();
  int tiled = 0;
  for (size_t k = 0; k < n; k++) {
    const Batch b = batches[k];
    const CProgram ph = render_script(b.roots, script, ScriptOptions{"hexagon", {}});
    if (ph.source.find("nfc_vrmpybus_acc(vacc") != std::string::npos) continue;   // int8 matmuls: the script has vrmpy (below)
    CHECK(after_first_line(ph.source) == after_first_line(b.prog.source));
    CHECK(ph.kernel_names == b.prog.kernel_names && ph.kernels == b.prog.kernels && ph.vector_kernels == b.prog.vector_kernels);
    CHECK(ph.arena_bytes == b.prog.arena_bytes && ph.temporaries == b.prog.temporaries && ph.target == "hexagon");
    if (after_first_line(ph.source) != after_first_line(b.prog.source)) std::printf("  (uopgen hexagon source differs: %s, %s)\n", b.label.c_str(), first_difference(b.prog.source, ph.source).c_str());
    // render_c keeps a malloc for an intermediate with a dimension of unknown meaning, even in a static program; the script, which
    // sees only sizes, places every intermediate in the arena. The sources are compared when render_c placed them all.
    const CProgram pc = render_c(b.roots);
    const CProgram ps = render_script(b.roots, script, ScriptOptions{"host", {}});
    CHECK(ps.kernel_names == pc.kernel_names);
    if (pc.unplanned == 0 && !pc.dynamic) {
      CHECK(after_first_line(ps.source) == after_first_line(pc.source) && ps.arena_bytes == pc.arena_bytes);
      if (after_first_line(ps.source) != after_first_line(pc.source)) std::printf("  (uopgen host source differs: %s, %s)\n", b.label.c_str(), first_difference(pc.source, ps.source).c_str());
    }
    for (int tile : {2, 3, 4}) {
      Batch t = b;
      t.label = b.label + ", uopgen --tile=" + std::to_string(tile);
      t.prog = render_script(b.roots, script, ScriptOptions{"hexagon", {"--tile=" + std::to_string(tile)}});
      bool any = false;
      for (const std::string& name : t.prog.kernel_names) any = any || name.find("[tile ") != std::string::npos;
      if (!any) continue;
      tiled++;
      batches.push_back(t);
    }
  }
  CHECK(tiled >= 6);   // the matmuls at each tile
  // int8: the script's matmuls in vrmpy (the B rows contiguous, K a multiple of 4); the rest is render_hexagon's code
  int vrmpy = 0;
  for (const Batch& b : int8_batches) {
    Batch t = b;
    t.label = b.label + ", uopgen";
    t.prog = render_script(b.roots, script, ScriptOptions{"hexagon", {}});
    for (const std::string& k : t.prog.kernel_names) vrmpy += k.find("[hvx vrmpy]") != std::string::npos;
    batches.push_back(t);
  }
  // a @ b with the casts before and after the movements (a @ b + bias reuses the first), e[:, 1:] @ b; not w^T, not K = 30. From hir:
  // MatMulInteger and QLinearMatMul (with its zero points' corrections); not the MatMulInteger of a QuantizeLinear's output, which the
  // script fuses into the matmul's loop (an int8 operand computed there, not read from a buffer)
  CHECK(vrmpy == 5);
  // --prefetch: l2fetch the next outer iteration's data (a hint; it changes no value); --overlap=dma: double-buffered copies of the
  // streamed rows, the vector loads reading the copies. Both run like the rest. --dma=udma: the same copies as user DMA descriptors;
  // qemu cannot run dmstart/dmwait, so these run the engine's model (NFC_UDMA_MODEL, targets/hvx.rb), which copies at the wait, and
  // hexagon_runs also builds them without the model (compile, assemble, link only). --vtcm=0: every operand that each outer iteration
  // reads whole by vector loads staged once (in a static array here, NFC_VTCM_TEST), at any size, so the small batches stage too.
  // --vtcm-chunk=0 / 4096: a reduction's staged rows in chunks of as few rows as keep them aligned (or of 4 KB), two in VTCM at a
  // time, the next copied while the loops compute on this one; the reduction resumes from the chunk before's sums.
  // --auto: per kernel, the copies for a reduction and l2fetch for the rest; a batch with both kinds gets both.
  int prefetched = 0, overlapped = 0, udma = 0, staged = 0, mixed = 0, chunked = 0;
  for (size_t k = 0; k < n; k++) {
    for (const char* opt : {"--prefetch", "--prefetch --tile=2", "--overlap=dma", "--overlap=dma --tile=2 --prefetch", "--dma=udma",
                            "--dma=udma --tile=2 --prefetch", "--overlap=dma --vtcm=0", "--dma=udma --vtcm=0 --tile=2", "--auto",
                            "--auto --vtcm=0 --dma=udma --tile=2", "--overlap=dma --vtcm=0 --vtcm-chunk=0",
                            "--dma=udma --vtcm=0 --vtcm-chunk=4096 --tile=2", "--auto --vtcm=0 --vtcm-chunk=0 --tile=3"}) {
      Batch t = batches[k];
      t.label = batches[k].label + ", uopgen " + opt;
      std::vector<std::string> a;
      std::istringstream in(opt);
      for (std::string w; in >> w;) a.push_back(w);
      t.prog = render_script(batches[k].roots, script, ScriptOptions{"hexagon", a});
      const bool vtcm = t.prog.source.find("nfc_dma_start(nfc_vtcm") != std::string::npos;
      const bool dma = vtcm || t.prog.source.find("nfc_dma_start(nfc_dma") != std::string::npos;
      const bool l2fetch = t.prog.source.find("nfc_l2fetch(&") != std::string::npos;
      if (!l2fetch && !dma) continue;
      if (std::string(opt).find("auto") != std::string::npos) mixed += l2fetch && dma;
      if (std::string(opt).find("vtcm") != std::string::npos) {
        if (!vtcm) continue;
        for (const std::string& kn : t.prog.kernel_names) chunked += kn.find("[vtcm chunks") != std::string::npos;
        t.prog.source.insert(t.prog.source.find('\n') + 1, kVtcmTest);
        staged++;
        // the staged copies are read: with the copies' destination never written, the results differ
        if (staged == 1) {
          Batch nc = t;
          for (size_t p; (p = nc.prog.source.find("nfc_dma_start(nfc_vtcm")) != std::string::npos;) nc.prog.source.replace(p, 14, "(void)(");
          const std::vector<Array> got = CModule::compile(nc.prog)->run(nc.envs[0]);
          bool differs = false;
          for (size_t r = 0; r < nc.roots.size(); r++) differs = differs || !same(evaluate_array(nc.roots[r], nc.envs[0]), got[r]);
          CHECK(differs);
        }
      }
      if (std::string(opt).find("udma") != std::string::npos) {
        if (!dma) continue;
        CHECK(t.prog.source.find("dmstart(%0)") != std::string::npos && t.prog.source.find("= dmwait") != std::string::npos);
        t.prog.source.insert(t.prog.source.find('\n') + 1, kUdmaModel);
        udma++;
        // the model is not the shim: without the waits, the vector loads read copies that never arrived. (The model's trap on a
        // descriptor reused before it is done would fire first, and CModule runs the program in this process: that check goes too.)
        if (udma == 1) {
          Batch nw = t;
          for (const std::string call : {"  nfc_dma_wait();\n", "  nfc_udma_check(d);\n"})
            for (size_t p; (p = nw.prog.source.find(call)) != std::string::npos;) nw.prog.source.replace(p, call.size(), "  /* removed */\n");
          const std::vector<Array> got = CModule::compile(nw.prog)->run(nw.envs[0]);
          bool differs = false;
          for (size_t r = 0; r < nw.roots.size(); r++) differs = differs || !same(evaluate_array(nw.roots[r], nw.envs[0]), got[r]);
          CHECK(differs);
        }
      }
      prefetched++;
      overlapped += dma;
      batches.push_back(t);
    }
  }
  CHECK(prefetched >= 8 && overlapped >= 4 && udma >= 4 && staged >= 4 && mixed >= 2 && chunked >= 6);
  CHECK_THROWS(render_script({batches[0].roots[0]}, script, ScriptOptions{"hexagon", {"--no-such-option"}}));
  std::printf("  uopgen: %zu batches rendered alike, %d tiled programs, %d with prefetches or DMA (%d DMA, %d user DMA, %d staged in VTCM, %d mixed by --auto, %d kernels in VTCM chunks), %d int8 matmuls in vrmpy\n",
              n, tiled, prefetched, overlapped, udma, staged, mixed, chunked, vrmpy);
}

static bool clang_has_hexagon(const std::string& clang);

// The vector forms of scripts/uopgen/targets/hvx.rb (uopgen.rb --describe-target=hexagon): each form's Ruby semantics on its cases
// against the interpreter, and the form's C, compiled for the host and for Hexagon (run under qemu when there is one), against them.
static std::vector<int64_t> words(const std::string& line) {
  std::vector<int64_t> v;
  std::istringstream in(line);
  for (int64_t x; in >> x;) v.push_back(x);
  return v;
}

static void target_forms() {
  const char* root = std::getenv("NFCXX_ROOT");
  const std::string script = std::string(root && *root ? root : ".") + "/scripts/uopgen/uopgen.rb";
  const char* ruby = std::getenv("NFCUOP_RUBY");
  const std::string rb = ruby && *ruby ? ruby : "ruby";
  if (!std::ifstream(script) || std::system((rb + " -e 1 > /dev/null 2>&1").c_str()) != 0) { std::printf("SKIP target forms: no ruby or no uopgen\n"); return; }
  FILE* f = popen((rb + " " + script + " --describe-target=hexagon").c_str(), "r");
  std::string text;
  char buf[65536];
  for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
  CHECK(pclose(f) == 0);
  const size_t at = text.find("\nsource\n");
  CHECK(at != std::string::npos);
  if (at == std::string::npos) return;
  std::istringstream head(text.substr(0, at + 1));
  std::string line, key;
  std::vector<int64_t> all;   // every form's wanted lanes, in order
  int forms = 0, declared = 0;
  std::getline(head, line);
  CHECK(std::sscanf(line.c_str(), "forms %d", &declared) == 1);
  std::string op, out, ins;
  std::vector<std::vector<int64_t>> args;
  auto finish = [&](const std::vector<int64_t>& want) {
    forms++;
    Op o = Op::Count_;
    for (int k = 0; k < static_cast<int>(Op::Count_); k++)
      if (op == name(static_cast<Op>(k))) o = static_cast<Op>(k);
    auto dtype = [](const std::string& s) { return s == "bool" ? DType::Bool : DType::Int32; };
    std::vector<DType> in_dt;
    for (size_t p = 0; p < ins.size();) {
      const size_t q = ins.find(',', p);
      in_dt.push_back(dtype(ins.substr(p, q - p)));
      p = q == std::string::npos ? ins.size() : q + 1;
    }
    CHECK(o != Op::Count_ && in_dt.size() == args.size());
    if (o == Op::Count_ || in_dt.size() != args.size()) return;
    Graph g;
    std::vector<const UOp*> src;
    Env env;
    const int64_t n = static_cast<int64_t>(want.size());
    for (size_t k = 0; k < args.size(); k++) {
      const std::string v = "a" + std::to_string(k);
      src.push_back(g.var(v, in_dt[k], {n}));
      Array a;
      a.dtype = in_dt[k];
      a.shape = {n};
      for (int64_t x : args[k]) {
        if (in_dt[k] == DType::Bool) CHECK(x == 0 || x == -1);   // a mask lane
        a.data.push_back(Scalar::from_int(in_dt[k], in_dt[k] == DType::Bool ? x != 0 : x));
      }
      env[v] = a;
    }
    const UOp* node = o == Op::Cast ? g.cast(src[0], dtype(out)) : g.alu(o, src);
    CHECK(node->dtype == dtype(out));
    const Array r = evaluate_array(node, env);
    int bad = 0;
    for (int64_t i = 0; i < n; i++) {
      const int64_t got = node->dtype == DType::Bool ? (r.data[i].i ? -1 : 0) : r.data[i].i;
      if (got != want[i] && bad++ < 3) std::printf("  form %s %s(%s) lane %lld: sem %lld, interpreter %lld\n", op.c_str(), out.c_str(), ins.c_str(), (long long)i, (long long)want[i], (long long)got);
    }
    CHECK(bad == 0);
    all.insert(all.end(), want.begin(), want.end());
  };
  while (std::getline(head, line)) {
    std::istringstream in(line);
    in >> key;
    if (key == "form") {
      in >> op >> out >> ins;
      args.clear();
    } else if (key == "arg") {
      args.push_back(words(line.substr(4)));
    } else if (key == "want") {
      finish(words(line.substr(5)));
    }
  }
  CHECK(forms == declared && forms >= 18);
  CProgram p;
  p.source = text.substr(at + 8);
  p.outputs.push_back(COutput{i32, {static_cast<int64_t>(all.size())}, {}, {}});
  auto agree = [&](const std::vector<Array>& got, const char* where) {
    CHECK(got.size() == 1 && got[0].data.size() == all.size());
    if (got.size() != 1 || got[0].data.size() != all.size()) return;
    int bad = 0;
    for (size_t i = 0; i < all.size(); i++)
      if (got[0].data[i].i != all[i] && bad++ < 3) std::printf("  %s: lane %zu of the forms: %lld, sem %lld\n", where, i, (long long)got[0].data[i].i, (long long)all[i]);
    CHECK(bad == 0);
  };
  agree(CModule::compile(p)->run({}), "host");
  const HexagonToolchain tc = HexagonToolchain::from_env();
  int ran = 0;
  if (clang_has_hexagon(tc.clang) && std::ifstream(tc.rt)) {
    p.target = "hexagon";
    std::shared_ptr<HexagonModule> m = HexagonModule::build(p, tc);
    if (!tc.qemu.empty()) { agree(m->run({}), "qemu-hexagon"); ran = 1; }
  }
  std::printf("  target forms: %d forms of targets/hvx.rb against the interpreter and the host%s\n", forms, ran ? " and qemu-hexagon" : "");
}

static void host_runs() {
  for (const Batch& b : batches) {
    std::shared_ptr<CModule> m = CModule::compile(b.prog);
    for (const Env& env : b.envs) compare(b, m->run(env), env, "host");
  }
}

static bool clang_has_hexagon(const std::string& clang) {
  const std::string cmd = clang + " --target=hexagon-unknown-linux-musl -ffreestanding -fsyntax-only -x c /dev/null > /dev/null 2>&1";
  return std::system(cmd.c_str()) == 0;
}

static void hexagon_runs() {
  const HexagonToolchain tc = HexagonToolchain::from_env();
  if (!clang_has_hexagon(tc.clang)) { std::printf("SKIP hexagon: %s has no Hexagon target\n", tc.clang.c_str()); return; }
  if (!std::ifstream(tc.rt)) { std::printf("SKIP hexagon: no %s (scripts/setup-hexagon-rt.sh)\n", tc.rt.c_str()); return; }
  int ran = 0, udma_built = 0;
  for (const Batch& b : batches) {
    std::shared_ptr<HexagonModule> m = HexagonModule::build(b.prog, tc);
    // the vector loop nests are HVX code: 128-byte vector loads and int32 lane arithmetic
    if (b.prog.vector_kernels > 0) {
      CHECK(m->assembly().find("vmem(") != std::string::npos || m->assembly().find("vmemu(") != std::string::npos);
      CHECK(m->assembly().find(".w = vadd(") != std::string::npos || m->assembly().find(".w = vmpyie") != std::string::npos ||
            m->assembly().find(".w = vmax(") != std::string::npos);
    }
    if (b.prog.source.find("nfc_l2fetch(&") != std::string::npos) CHECK(m->assembly().find("l2fetch(") != std::string::npos);
    // --dma=udma: the program as a device would run it, without the model: built (compiled, assembled, linked) but not run
    if (const size_t at = b.prog.source.find(kUdmaModel); at != std::string::npos) {
      CProgram dev = b.prog;
      dev.source.erase(at, std::strlen(kUdmaModel));
      std::shared_ptr<HexagonModule> d = HexagonModule::build(dev, tc);
      CHECK(d->assembly().find("dmstart(") != std::string::npos && d->assembly().find("dmlink(") != std::string::npos);
      CHECK(d->assembly().find(" = dmwait") != std::string::npos && d->assembly().find("):at") != std::string::npos);
      CHECK(m->assembly().find("dmstart(") == std::string::npos && m->assembly().find("dmwait") == std::string::npos);
      udma_built++;
    }
    if (tc.qemu.empty()) continue;
    for (const Env& env : b.envs) compare(b, m->run(env), env, "qemu-hexagon");
    ran++;
  }
  std::printf("  hexagon: %d user DMA programs built for a device (dmstart/dmlink/dmwait; not run: qemu cannot)\n", udma_built);
  CHECK(udma_built >= 4);
  if (tc.qemu.empty()) std::printf("SKIP hexagon runs: $NFCUOP_HEXAGON_QEMU is not set (built %zu programs)\n", batches.size());
  else std::printf("  hexagon: %d programs run under %s\n", ran, tc.qemu.c_str());
}

int main() {
  try {
    structure();
    random_int_graphs();
    matmuls();
    int8_graphs();
    scalar_dtypes();
    script_runs();
    target_forms();
    host_runs();
    hexagon_runs();
  } catch (const Error& e) {
    std::printf("FAIL: Error: %s\n", e.what());
    failed++;
  }
  std::printf("test_hexagon: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
