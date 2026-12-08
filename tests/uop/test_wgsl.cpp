// nfcuop WGSL rendering (nfcuop_wgsl.hpp): the generated module matches a golden text, the unsupported graphs are refused,
// and the cases for the WebGPU runner (tests/uop/wgsl/run.sh) are written to the directory given as argv[1].
// NFCUOP_UPDATE_GOLDEN=1 rewrites the golden file.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "nfcuop_wgsl.hpp"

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

static const char* kGolden = "tests/uop/golden/wgsl_add_mul_reduce.wgsl";

// The inputs of the graphs: deterministic values with both signs.
static Array input(const Shape& shape, double base, double step) {
  std::vector<double> v;
  for (int64_t i = 0; i < numel(shape); i++) v.push_back(base + step * static_cast<double>(i));
  return Array::from_doubles(DType::Float32, shape, v);
}

// One JS line per array: floats as they print in %.9g (a Float32 reads back exactly), with Infinity and NaN for the
// non-finite ones; ints and Bools (0 or 1) as integers.
static std::string js_array(const Array& a) {
  std::string s = "[";
  for (size_t i = 0; i < a.data.size(); i++) {
    char buf[64];
    const Scalar& v = a.data[i];
    if (!is_float(a.dtype)) std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(v.i));
    else if (std::isnan(v.f)) std::snprintf(buf, sizeof buf, "NaN");
    else if (std::isinf(v.f)) std::snprintf(buf, sizeof buf, v.f > 0 ? "Infinity" : "-Infinity");
    else std::snprintf(buf, sizeof buf, "%.9g", v.f);
    s += (i ? "," : "") + std::string(buf);
  }
  return s + "]";
}

// Writes `window.CASE = {...}` for the runner: the module, its buffers and kernels, the inputs by name, and the
// interpreter's result.
static void write_case(const std::string& path, const WgslProgram& p, const UOp* root,
                       const std::map<std::string, Array>& vars, double rtol = 1e-6, double atol = 0) {
  std::ofstream f(path);
  f << "window.CASE = {\n  source: " << "`" << p.source << "`,\n";
  f << "  buffers: [";
  for (size_t b = 0; b < p.buffers.size(); b++)
    f << (b ? ", " : "") << "{name: \"" << p.buffers[b].name << "\", count: " << p.buffers[b].count
      << ", input: " << (p.buffers[b].input ? "true" : "false") << ", type: \"" << p.buffers[b].type << "\"}";
  f << "],\n  kernels: [";
  for (size_t k = 0; k < p.kernels.size(); k++) {
    const WgslKernel& kr = p.kernels[k];
    f << (k ? ", " : "") << "{entry: \"" << kr.entry << "\", out: " << kr.out << ", count: " << kr.count
      << ", bindings: [";
    for (size_t j = 0; j < kr.bindings.size(); j++) f << (j ? ", " : "") << kr.bindings[j];
    f << "]}";
  }
  f << "],\n  output: " << p.output << ",\n  inputs: {";
  bool first = true;
  for (const auto& [name, arr] : vars) {
    f << (first ? "" : ", ") << name << ": " << js_array(arr);
    first = false;
  }
  Array want = evaluate_array(root, vars);
  f << "},\n  expected: " << js_array(want) << ",\n  rtol: " << rtol << ",\n  atol: " << atol << "\n};\n";
}


// One WebGPU case: a root, its inputs, and the float tolerance (relative, absolute) the runner allows.
struct Case {
  std::string name;
  const UOp* root;
  std::map<std::string, Array> vars;
  double rtol = 1e-6, atol = 0;
};

static Array values(DType d, const Shape& shape, const std::vector<double>& v) { return Array::from_doubles(d, shape, v); }
static Array ints(const Shape& shape, const std::vector<int64_t>& v) {
  std::vector<Scalar> s;
  for (int64_t x : v) s.push_back(Scalar::from_int(DType::Int32, x));
  Array a;
  a.dtype = DType::Int32;
  a.shape = shape;
  a.data = s;
  return a;
}

// The coverage cases (see main). Transcendental functions get a looser tolerance: WGSL allows them several ulp (sin and cos
// an absolute 2^-11 on [-pi, pi], the inverse and hyperbolic functions what their formulas give).
static void coverage_cases(Graph& g, std::vector<Case>& cases) {
  const double nan = std::nan(""), inf = HUGE_VAL;
  const Shape s8{8};
  auto fvar = [&](const char* n, const Shape& sh = {8}) { return g.var(n, DType::Float32, sh); };
  auto ivar = [&](const char* n, const Shape& sh = {8}) { return g.var(n, DType::Int32, sh); };
  auto bvar = [&](const char* n, const Shape& sh = {8}) { return g.var(n, DType::Bool, sh); };
  auto f8 = [&](std::vector<double> v) { return values(DType::Float32, s8, v); };
  auto i8 = [&](std::vector<int64_t> v) { return ints(s8, v); };
  auto b8 = [&](std::vector<double> v) { return values(DType::Bool, s8, v); };
  const double tr = 2e-4, ta = 1e-5;  // transcendental tolerance

  // Float unary ops, each on its domain.
  struct U { const char* name; Op op; std::vector<double> x; };
  const std::vector<U> unary = {
      {"exp2", Op::Exp2, {-3, -1.5, -0.25, 0, 0.5, 1, 2.75, 3}},
      {"log2", Op::Log2, {0.1, 0.5, 0.99, 1, 1.01, 2, 3.5, 1000}},
      {"sin", Op::Sin, {-3, -1.5, -0.5, -0.001, 0, 0.75, 1.5, 3}},
      {"acos", Op::Acos, {-0.99, -0.5, -0.1, 0, 0.1, 0.5, 0.9, 1}},
      {"acosh", Op::Acosh, {1, 1.001, 1.1, 1.5, 2, 3, 5, 10}},
      {"asin", Op::Asin, {-0.99, -0.5, -0.1, 0, 0.001, 0.5, 0.9, 1}},
      {"asinh", Op::Asinh, {-3, -1, -0.1, 0, 0.001, 0.5, 2, 5}},
      {"atan", Op::Atan, {-10, -1, -0.1, 0, 0.001, 0.5, 2, 50}},
      {"atanh", Op::Atanh, {-0.9, -0.5, -0.1, 0, 0.001, 0.25, 0.5, 0.9}},
      {"cosh", Op::Cosh, {-3, -1, -0.1, 0, 0.001, 0.5, 2, 5}},
      {"sinh", Op::Sinh, {-3, -1, -0.1, 0, 0.001, 0.5, 2, 5}},
      {"tan", Op::Tan, {-1.2, -0.7, -0.1, 0, 0.001, 0.5, 1, 1.4}},
      {"expm1", Op::Expm1, {-3, -0.5, -1e-3, -1e-7, 0, 1e-7, 1e-3, 2}},
      {"log1p", Op::Log1p, {-0.5, -1e-3, -1e-7, 0, 1e-7, 1e-3, 1, 100}},
      {"log10", Op::Log10, {0.001, 0.1, 0.5, 1, 2, 10, 123.5, 1e6}},
      {"sqrt", Op::Sqrt, {0, 1e-6, 0.25, 1, 2, 3, 100, 1e6}},
  };
  for (const U& u : unary) cases.push_back({u.name, g.alu(u.op, {fvar("x")}), {{"x", f8(u.x)}}, tr, ta});
  // Round: ties go to even.
  cases.push_back({"round", g.round(fvar("x")), {{"x", f8({-2.5, -1.5, -0.5, 0.5, 1.5, 2.5, 2.4, -3.7})}}});
  cases.push_back({"atan2", g.atan2(fvar("y"), fvar("x")),
                   {{"y", f8({1, 1, -1, -1, 0, 0.5, 3, -2})}, {"x", f8({1, -1, 1, -1, -1, 2, -0.5, 0.001})}}, tr, ta});

  // Max ignoring a NaN operand, and arithmetic on infinite inputs (non-finite constants are refused, see main).
  cases.push_back({"max_nan", g.max(fvar("x"), fvar("y")),
                   {{"x", f8({nan, 1, nan, -2, 3, -inf, inf, 0})}, {"y", f8({1, nan, nan, -3, 3, 5, -1, -0.0})}}});
  cases.push_back({"mul_inf_input", g.mul(fvar("x"), fvar("y")),
                   {{"x", f8({-2, -1e-30, 0, 1, inf, -inf, nan, 7})}, {"y", f8({inf, inf, inf, -inf, 2, 0.5, 1, -inf})}}});

  // Int32: wrapping arithmetic, truncating division, numpy shifts, bit ops.
  const std::vector<int64_t> big = {2147483647, -2147483647 - 1, 7, -7, 100000, -1, 0, 46341};
  const std::vector<int64_t> other = {1, -1, 2, 2, 100000, -2147483647 - 1, -5, 46341};
  for (auto [name, op] : std::vector<std::pair<const char*, Op>>{
           {"i32_add", Op::Add}, {"i32_sub", Op::Sub}, {"i32_mul", Op::Mul}, {"i32_max", Op::Max},
           {"i32_and", Op::And}, {"i32_or", Op::Or}, {"i32_xor", Op::Xor}})
    cases.push_back({name, g.alu(op, {ivar("a"), ivar("b")}), {{"a", i8(big)}, {"b", i8(other)}}});
  cases.push_back({"i32_neg", g.neg(ivar("a")), {{"a", i8(big)}}});
  const std::vector<int64_t> num = {7, -7, 7, -7, -2147483647 - 1, 100, -1, 0};
  const std::vector<int64_t> den = {2, 2, -2, -2, -1, 7, 3, 5};
  cases.push_back({"i32_idiv", g.idiv(ivar("a"), ivar("b")), {{"a", i8(num)}, {"b", i8(den)}}});
  cases.push_back({"i32_mod", g.mod(ivar("a"), ivar("b")), {{"a", i8(num)}, {"b", i8(den)}}});
  const std::vector<int64_t> sv = {1, -1, 5, -5, 1, -8, 3, -2147483647 - 1};
  const std::vector<int64_t> cnt = {0, 1, 31, 31, 32, 40, -1, 4};
  cases.push_back({"i32_shl", g.shl(ivar("a"), ivar("b")), {{"a", i8(sv)}, {"b", i8(cnt)}}});
  cases.push_back({"i32_shr", g.shr(ivar("a"), ivar("b")), {{"a", i8(sv)}, {"b", i8(cnt)}}});
  cases.push_back({"i32_shl_const", g.shl(ivar("a"), g.iconst(DType::Int32, 3, s8)), {{"a", i8(sv)}}});
  cases.push_back({"i32_shr_const_wide", g.shr(ivar("a"), g.iconst(DType::Int32, 40, s8)), {{"a", i8(sv)}}});
  cases.push_back({"i32_shl_const_wide", g.shl(ivar("a"), g.iconst(DType::Int32, 32, s8)), {{"a", i8(sv)}}});
  cases.push_back({"i32_reduce_sum", g.reduce_sum(ivar("a", {2, 4}), {1}),
                   {{"a", ints({2, 4}, {2147483647, 1, 5, -3, -2147483647 - 1, -1, 4, 9})}}});
  cases.push_back({"i32_reduce_max", g.reduce_max(ivar("a", {2, 4}), {0}),
                   {{"a", ints({2, 4}, {3, -1, 5, -3, -2147483647 - 1, -1, 4, 9})}}});

  // Comparisons, Bool ops and Where.
  const Array fx = f8({nan, 1, -1, 2, -0.0, inf, -inf, 3}), fy = f8({1, nan, -1, 3, 0, 1, 1, 2});
  cases.push_back({"f32_cmplt", g.cmplt(fvar("x"), fvar("y")), {{"x", fx}, {"y", fy}}});
  cases.push_back({"f32_cmpne", g.cmpne(fvar("x"), fvar("y")), {{"x", fx}, {"y", fy}}});
  cases.push_back({"i32_cmplt", g.cmplt(ivar("a"), ivar("b")), {{"a", i8(big)}, {"b", i8(other)}}});
  const Array bp = b8({0, 0, 1, 1, 0, 1, 0, 1}), bq = b8({0, 1, 0, 1, 1, 1, 0, 0});
  for (auto [name, op] : std::vector<std::pair<const char*, Op>>{
           {"bool_and", Op::And}, {"bool_or", Op::Or}, {"bool_xor", Op::Xor}, {"bool_cmplt", Op::CmpLt},
           {"bool_cmpne", Op::CmpNe}})
    cases.push_back({name, g.alu(op, {bvar("p"), bvar("q")}), {{"p", bp}, {"q", bq}}});
  cases.push_back({"where", g.where(g.cmplt(fvar("x"), fvar("y")), fvar("x"), fvar("y")), {{"x", fx}, {"y", fy}}});
  cases.push_back({"where_i32", g.where(bvar("p"), ivar("a"), g.iconst(DType::Int32, -9, s8)), {{"p", bp}, {"a", i8(big)}}});

  // Casts: f32 -> i32 truncates and saturates, NaN -> 0; i32 -> f32 rounds; Bool both ways.
  cases.push_back({"cast_f32_i32", g.cast(fvar("x"), DType::Int32),
                   {{"x", f8({2.7, -2.7, 3e9, -3e9, nan, inf, -0.9, 2147483520.0})}}});
  cases.push_back({"cast_i32_f32", g.cast(ivar("a"), DType::Float32),
                   {{"a", i8({16777217, -16777217, 2147483647, -5, 0, 123456789, 1, -2147483647 - 1})}}});
  cases.push_back({"cast_f32_bool", g.cast(fvar("x"), DType::Bool), {{"x", f8({0, -0.0, nan, 1, -1e-30, inf, 2, 0})}}});
  cases.push_back({"cast_i32_bool", g.cast(ivar("a"), DType::Bool), {{"a", i8(big)}}});
  cases.push_back({"cast_bool_f32", g.cast(bvar("p"), DType::Float32), {{"p", bp}}});
  cases.push_back({"cast_bool_i32", g.cast(bvar("p"), DType::Int32), {{"p", bp}}});

  // Movement ops, on a 2x3x4 input with distinct values.
  std::vector<double> v24;
  for (int i = 0; i < 24; i++) v24.push_back(i * 1.5 - 7);
  const Array x24 = values(DType::Float32, {2, 3, 4}, v24);
  auto x3 = [&]() { return fvar("x", {2, 3, 4}); };
  cases.push_back({"reshape", g.reshape(x3(), {4, 6}), {{"x", x24}}});
  cases.push_back({"permute", g.permute(x3(), {2, 0, 1}), {{"x", x24}}});
  cases.push_back({"expand", g.expand(fvar("x", {1, 3, 1}), {2, 3, 4}), {{"x", values(DType::Float32, {1, 3, 1}, {1, 2, 3})}}});
  cases.push_back({"shrink", g.shrink(x3(), {1, 1, 0}, {2, 3, 3}), {{"x", x24}}});
  cases.push_back({"pad", g.pad(x3(), {0, 2, 1}, {1, 0, 2}), {{"x", x24}}});
  cases.push_back({"flip", g.flip(x3(), {0, 2}), {{"x", x24}}});
  cases.push_back({"pad_i32", g.pad(ivar("a", {2, 4}), {1, 0}, {0, 3}), {{"a", ints({2, 4}, big)}}});
  cases.push_back({"movement_chain", g.add(g.flip(g.permute(g.pad(x3(), {0, 1, 0}, {0, 0, 1}), {2, 1, 0}), {1}),
                                           g.fconst(DType::Float32, 0.5, {5, 4, 2})),
                   {{"x", x24}}});
  // Reductions over several axes, and a ReduceMax with NaN in its input.
  cases.push_back({"reduce_sum_axes", g.reduce_sum(x3(), {0, 2}), {{"x", x24}}});
  cases.push_back({"reduce_max", g.reduce_max(fvar("x", {2, 4}), {1}),
                   {{"x", values(DType::Float32, {2, 4}, {nan, 1, 5, -3, -inf, nan, nan, nan})}}});

  // Leaf roots: a Var root is its own buffer (no kernel), a Const root is a fill kernel.
  cases.push_back({"var_root", fvar("x", {2, 3}), {{"x", values(DType::Float32, {2, 3}, {1, 2, 3, 4, 5, 6})}}});
  cases.push_back({"const_root", g.iconst(DType::Int32, -7, {2, 3}), {}});
}

int main(int argc, char** argv) {
  // Graph A: a reduction over the sum of x and y scaled by 2, the shape of a reduce after elementwise ops.
  Graph ga;
  const UOp* x = ga.var("x", DType::Float32, {2, 3});
  const UOp* y = ga.var("y", DType::Float32, {2, 3});
  const UOp* two = ga.fconst(DType::Float32, 2.0, {2, 3});
  const UOp* root_a = ga.reduce_sum(ga.mul(ga.add(x, y), two), {1});

  WgslProgram pa = render_wgsl(root_a);
  CHECK(pa.kernels.size() == 3);   // add, mul, reduce: one kernel per node
  CHECK(pa.output == pa.buffers.size() - 1);
  CHECK(pa.shape == (Shape{2, 1}));

  // The golden text. NFCUOP_UPDATE_GOLDEN=1 writes it.
  if (std::getenv("NFCUOP_UPDATE_GOLDEN")) {
    std::ofstream(kGolden) << pa.source;
    std::printf("wrote %s\n", kGolden);
  } else {
    std::ifstream g(kGolden);
    std::stringstream ss;
    ss << g.rdbuf();
    CHECK(g.good());
    CHECK(ss.str() == pa.source);
  }

  // Graph B: every elementwise op the renderer has, on the same inputs, and a sqrt of a sum of squares.
  Graph gb;
  const UOp* bx = gb.var("x", DType::Float32, {2, 3});
  const UOp* by = gb.var("y", DType::Float32, {2, 3});
  const UOp* one = gb.fconst(DType::Float32, 1.0, {2, 3});
  const UOp* norm = gb.sqrt(gb.add(gb.mul(bx, bx), one));
  const UOp* root_b = gb.fdiv(gb.sub(gb.max(bx, by), gb.neg(by)), norm);
  WgslProgram pb = render_wgsl(root_b);
  CHECK(pb.kernels.size() == 7);

  // Coverage cases: one root op each, so a failure names the op. Every case renders, and is written for the WebGPU runner,
  // which compares it with the interpreter.
  std::vector<Case> cases;
  cases.push_back({"reduce", root_a, {{"x", input({2, 3}, -0.7, 0.1)}, {"y", input({2, 3}, 1.3, -0.2)}}});
  cases.push_back({"elementwise", root_b, {{"x", input({2, 3}, -0.9, 0.35)}, {"y", input({2, 3}, 0.6, 0.25)}}});
  Graph g;
  coverage_cases(g, cases);
  for (const Case& c : cases) {
    WgslProgram p = render_wgsl(c.root);
    CHECK(p.shape == c.root->shape);
    CHECK(p.buffers[p.output].count == numel(c.root->shape));
    CHECK(p.source.find("@compute") != std::string::npos || p.kernels.empty());
  }

  // What the renderer still refuses: dtypes with no WGSL type here, a Bool reduction, a constant zero divisor.
  Graph gr;
  const UOp* rd = gr.var("d", DType::Float64, {2});
  CHECK_THROWS(render_wgsl(gr.add(rd, rd)));
  const UOp* rl = gr.var("l", DType::Int64, {2});
  CHECK_THROWS(render_wgsl(gr.add(rl, rl)));
  const UOp* r8 = gr.var("q", DType::Int8, {2});
  CHECK_THROWS(render_wgsl(gr.add(r8, r8)));
  const UOp* rx = gr.var("x", DType::Float32, {2, 3});
  CHECK_THROWS(render_wgsl(gr.cast(rx, DType::Float64)));
  const UOp* rb = gr.var("b", DType::Bool, {2, 3});
  CHECK_THROWS(render_wgsl(gr.reduce_sum(rb, {1})));
  const UOp* ri = gr.var("i", DType::Int32, {2});
  CHECK_THROWS(render_wgsl(gr.idiv(ri, gr.iconst(DType::Int32, 0, {2}))));
  CHECK_THROWS(render_wgsl(gr.mod(ri, gr.iconst(DType::Int32, 0, {2}))));
  CHECK_THROWS(render_wgsl(gr.mul(rx, gr.fconst(DType::Float32, HUGE_VAL, {2, 3}))));
  CHECK_THROWS(render_wgsl(gr.max(rx, gr.fconst(DType::Float32, std::nan(""), {2, 3}))));
  // A node too large for one dispatch dimension (65535 workgroups of 64): the expanded product of a 256 x 256 matmul.
  const UOp* rm = gr.var("m", DType::Float32, {256, 256, 1});
  CHECK_THROWS(render_wgsl(gr.reduce_sum(gr.mul(gr.expand(rm, {256, 256, 256}), gr.expand(rm, {256, 256, 256})), {1})));

  if (argc > 1) {
    const std::string dir = argv[1];
    for (const Case& c : cases) write_case(dir + "/case_" + c.name + ".js", render_wgsl(c.root), c.root, c.vars, c.rtol, c.atol);
  }

  std::printf("%d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
