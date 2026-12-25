// Graphs with inputs for the tests of the Apple back ends (test_metal.cpp, test_coreml.cpp): each op on its domain and on its edge
// values, movement ops, reductions, rows and matmuls. The expected values are the interpreter's.
#pragma once
#include <cmath>
#include <deque>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "nfcuop_ut.hpp"

namespace device_cases {
using namespace nfcuop;

enum Kind { Exact, Reorder, Trans };   // the interpreter's bits; sums in another order; transcendental functions

struct Case {
  std::string label;
  std::vector<const UOp*> roots;
  std::map<std::string, Array> feeds;
  Kind kind = Exact;
  int matmuls = -1;   // how many matmul kernels it has (-1: not checked)
};

inline Array random_array(const Shape& shape, uint32_t seed, double scale = 1.0) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> nd(0.0, scale);
  std::vector<double> v(static_cast<size_t>(numel(shape)));
  for (double& x : v) x = static_cast<float>(nd(rng));
  return Array::from_doubles(DType::Float32, shape, v);
}
inline Array ints(DType d, const Shape& shape, const std::vector<int64_t>& v) {
  Array a;
  a.dtype = d;
  a.shape = shape;
  for (int64_t x : v) a.data.push_back(Scalar::from_int(d, x));
  return a;
}

// Every op by itself. The graphs live in g.
inline std::vector<Case> op_cases(Graph& g) {
  std::vector<Case> cs;
  const double nan = std::nan(""), inf = HUGE_VAL;
  const Shape s8{8};
  auto f8 = [&](const std::vector<double>& v) { return Array::from_doubles(DType::Float32, s8, v); };
  auto V = [&](const char* n, DType d = DType::Float32, const Shape& s = {8}) { return g.var(n, d, s); };
  const struct { const char* name; Op op; std::vector<double> x; } unary[] = {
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
      {"log10", Op::Log10, {0.001, 0.1, 0.5, 1, 2, 10, 123.5, 1e4}},
  };
  for (const auto& u : unary) cs.push_back({u.name, {g.alu(u.op, {V("x")})}, {{"x", f8(u.x)}}, Trans});
  cs.push_back({"sqrt", {g.sqrt(V("x"))}, {{"x", f8({0, 1e-3, 0.25, 1, 2, 3, 100, 1e4})}}});
  cs.push_back({"round", {g.round(V("x"))}, {{"x", f8({-2.5, -1.5, -0.5, 0.5, 1.5, 2.5, 2.4, -3.7})}}});
  cs.push_back({"atan2", {g.atan2(V("y"), V("x"))},
                {{"y", f8({1, 1, -1, -1, 0, 0.5, 3, -2})}, {"x", f8({1, -1, 1, -1, -1, 2, -0.5, 0.001})}}, Trans});
  const Array fx = f8({1.5, -2, 0.1, 7, -0.25, 3, 100, -9}), fy = f8({2, 3, -0.3, 0.5, -4, 3, 0.01, 8});
  for (auto [n, op] : std::vector<std::pair<const char*, Op>>{{"add", Op::Add}, {"sub", Op::Sub}, {"mul", Op::Mul}, {"fdiv", Op::FDiv}, {"max", Op::Max},
                                                             {"cmplt", Op::CmpLt}, {"cmpne", Op::CmpNe}})
    cs.push_back({n, {g.alu(op, {V("x"), V("y")})}, {{"x", fx}, {"y", fy}}});
  cs.push_back({"neg", {g.neg(V("x"))}, {{"x", fx}}});
  // NaN and infinity
  const Array ex = f8({nan, 1, nan, -2, 3, -inf, inf, 0}), ey = f8({1, nan, nan, -3, 3, 5, -1, 2});
  for (auto [n, op] : std::vector<std::pair<const char*, Op>>{{"max nan", Op::Max}, {"cmplt nan", Op::CmpLt}, {"cmpne nan", Op::CmpNe}, {"mul inf", Op::Mul}})
    cs.push_back({n, {g.alu(op, {V("x"), V("y")})}, {{"x", ex}, {"y", ey}}});
  cs.push_back({"inf constant", {g.where(g.cmplt(V("x"), V("y")), V("x"), g.fconst(DType::Float32, -inf, s8))}, {{"x", fx}, {"y", fy}}});
  // Int32
  const Array ia = ints(DType::Int32, s8, {2147483647, -2147483648LL, 7, -7, 100000, -1, 0, 46341}),
              ib = ints(DType::Int32, s8, {1, -1, 2, 2, 100000, -2147483648LL, -5, 46341});
  for (auto [n, op] : std::vector<std::pair<const char*, Op>>{{"i32 add", Op::Add}, {"i32 sub", Op::Sub}, {"i32 mul", Op::Mul}, {"i32 max", Op::Max},
                                                             {"i32 idiv", Op::IDiv}, {"i32 mod", Op::Mod}, {"i32 and", Op::And}, {"i32 or", Op::Or},
                                                             {"i32 xor", Op::Xor}, {"i32 cmplt", Op::CmpLt}, {"i32 cmpne", Op::CmpNe}})
    cs.push_back({n, {g.alu(op, {V("a", DType::Int32), V("b", DType::Int32)})}, {{"a", ia}, {"b", ib}}});
  cs.push_back({"i32 neg", {g.neg(V("a", DType::Int32))}, {{"a", ia}}});
  const Array sv = ints(DType::Int32, s8, {1, -1, 5, -5, 1, -8, 3, -2147483648LL}), sc = ints(DType::Int32, s8, {0, 1, 31, 31, 32, 40, -1, 4});
  cs.push_back({"i32 shl", {g.shl(V("a", DType::Int32), V("b", DType::Int32))}, {{"a", sv}, {"b", sc}}});
  cs.push_back({"i32 shr", {g.shr(V("a", DType::Int32), V("b", DType::Int32))}, {{"a", sv}, {"b", sc}}});
  // Bool, Where, casts
  const Array p = ints(DType::Bool, s8, {0, 0, 1, 1, 0, 1, 0, 1}), q = ints(DType::Bool, s8, {0, 1, 0, 1, 1, 1, 0, 0});
  for (auto [n, op] : std::vector<std::pair<const char*, Op>>{{"bool and", Op::And}, {"bool or", Op::Or}, {"bool xor", Op::Xor}, {"bool cmpne", Op::CmpNe}})
    cs.push_back({n, {g.alu(op, {V("p", DType::Bool), V("q", DType::Bool)})}, {{"p", p}, {"q", q}}});
  cs.push_back({"where", {g.where(V("p", DType::Bool), V("x"), V("y"))}, {{"p", p}, {"x", fx}, {"y", fy}}});
  cs.push_back({"where i32", {g.where(V("p", DType::Bool), V("a", DType::Int32), g.iconst(DType::Int32, -9, s8))}, {{"p", p}, {"a", ia}}});
  cs.push_back({"cast f32 i32", {g.cast(V("x"), DType::Int32)}, {{"x", f8({2.7, -2.7, 0, 1000.5, -1000.5, 5, -0.9, 0.9})}}});
  cs.push_back({"cast f32 i32 edges", {g.cast(V("x"), DType::Int32)}, {{"x", f8({3e9, -3e9, nan, inf, -inf, 2147483520.0, -2147483648.0, 1})}}});
  cs.push_back({"cast i32 f32", {g.cast(V("a", DType::Int32), DType::Float32)}, {{"a", ints(DType::Int32, s8, {1, -5, 0, 1234, -999, 77, 2, 3})}}});
  cs.push_back({"cast f32 bool", {g.cast(V("x"), DType::Bool)}, {{"x", f8({0, -0.0, 1, 2, -1, 0.5, 0, 3})}}});
  cs.push_back({"cast bool f32", {g.cast(V("p", DType::Bool), DType::Float32)}, {{"p", p}}});
  // Int8 and Int64
  const Array ba = ints(DType::Int8, s8, {127, -128, 5, -5, 100, 1, 0, -1}), bb = ints(DType::Int8, s8, {1, -1, 3, 3, 100, -7, 5, -128});
  cs.push_back({"i8 arithmetic", {g.max(g.mul(V("a8", DType::Int8), V("b8", DType::Int8)), g.add(V("a8", DType::Int8), V("b8", DType::Int8)))}, {{"a8", ba}, {"b8", bb}}});
  const Array la = ints(DType::Int64, s8, {INT64_MAX, INT64_MIN, 1LL << 40, -(1LL << 40), 12345678901LL, -1, 0, 3}),
              lb = ints(DType::Int64, s8, {1, -1, 7, 7, 1000003, 5, 9, -2});
  for (auto [n, op] : std::vector<std::pair<const char*, Op>>{{"i64 add", Op::Add}, {"i64 mul", Op::Mul}, {"i64 idiv", Op::IDiv}, {"i64 mod", Op::Mod}})
    cs.push_back({n, {g.alu(op, {V("a64", DType::Int64), V("b64", DType::Int64)})}, {{"a64", la}, {"b64", lb}}});
  // movement ops
  std::vector<double> v24;
  for (int i = 0; i < 24; i++) v24.push_back(i * 1.5 - 7);
  const Array x24 = Array::from_doubles(DType::Float32, {2, 3, 4}, v24);
  const UOp* x3 = V("x3", DType::Float32, {2, 3, 4});
  const std::map<std::string, Array> fx3{{"x3", x24}};
  cs.push_back({"reshape", {g.reshape(x3, {4, 6})}, fx3});
  cs.push_back({"permute", {g.permute(x3, {2, 0, 1})}, fx3});
  cs.push_back({"expand", {g.expand(V("e", DType::Float32, {1, 3, 1}), {2, 3, 4})}, {{"e", Array::from_doubles(DType::Float32, {1, 3, 1}, {1, 2, 3})}}});
  cs.push_back({"expand moved", {g.pad(g.flip(g.shrink(g.permute(g.expand(V("e", DType::Float32, {1, 3, 1}), {2, 3, 4}), {1, 2, 0}), {0, 1, 0}, {2, 4, 2}), {0, 1}), {1, 0, 1}, {0, 2, 0})},
                {{"e", Array::from_doubles(DType::Float32, {1, 3, 1}, {1, 2, 3})}}});
  cs.push_back({"shrink", {g.shrink(x3, {1, 1, 0}, {2, 3, 3})}, fx3});
  cs.push_back({"pad", {g.pad(x3, {0, 2, 1}, {1, 0, 2})}, fx3});
  cs.push_back({"flip", {g.flip(x3, {0, 2})}, fx3});
  cs.push_back({"sum axes", {g.reduce_sum(x3, {0, 2})}, fx3});
  cs.push_back({"max axes", {g.reduce_max(x3, {1})}, fx3});
  cs.push_back({"sum of an expand", {g.reduce_sum(g.expand(V("e", DType::Float32, {1, 3, 1}), {2, 3, 4}), {0, 2})},
                {{"e", Array::from_doubles(DType::Float32, {1, 3, 1}, {1, 2, 3})}}});
  cs.push_back({"scalar result", {g.reshape(g.reduce_sum(x3, {0, 1, 2}), {})}, fx3});
  std::vector<double> v5;
  for (int i = 0; i < 360; i++) v5.push_back(i * 0.25 - 40);
  const UOp* x5 = V("x5", DType::Float32, {2, 3, 4, 3, 5});
  cs.push_back({"five axes", {g.neg(x5), g.permute(x5, {4, 2, 0, 3, 1}), g.reshape(x5, {6, 4, 15})}, {{"x5", Array::from_doubles(DType::Float32, {2, 3, 4, 3, 5}, v5)}}});
  // leaves, and an output given twice
  cs.push_back({"var root", {x3}, fx3});
  cs.push_back({"const root", {g.iconst(DType::Int32, -7, {2, 3})}, {}});
  const UOp* twice = g.add(x3, x3);
  cs.push_back({"output twice", {twice, twice, g.neg(twice)}, fx3});
  // many reductions, some given twice or in two shapes (the ANE's compiler mixed them up)
  const auto wide = [&](const char* n) { return V(n, DType::Float32, {5, 244}); };
  const UOp *r1 = wide("r1"), *r2 = wide("r2"), *once = g.reduce_max(r1, {1});
  const std::map<std::string, Array> fr{{"r1", random_array({5, 244}, 50)}, {"r2", random_array({5, 244}, 51)}}, fr1{{"r1", fr.at("r1")}};
  cs.push_back({"many reductions", {g.reduce_sum(r1, {0}), g.reduce_sum(r1, {1}), g.reduce_max(r1, {0}), g.reduce_max(r2, {0}), once, g.reduce_sum(r2, {0}), g.reduce_max(r2, {1})}, fr, Reorder});
  cs.push_back({"reductions given twice", {g.reduce_max(r1, {0}), g.reduce_sum(r1, {0}), once, g.reduce_sum(r1, {1}), once, g.reshape(once, {5})}, fr1, Reorder});
  return cs;
}

// Larger graphs. The sessions own them.
inline std::vector<Case> net_cases(std::deque<ut::Session>& ss) {
  std::vector<Case> cs;
  auto session = [&]() -> ut::Session& { ss.emplace_back(); return ss.back(); };
  {
    auto& s = session();
    auto x = s.placeholder("x", {7, 33}), y = s.placeholder("y", {33});
    auto z = ((x * y + x / (y * y + 1.0)).sqrt() - x).max(1, true) / 3.0;
    cs.push_back({"elementwise and max", {(x * y + x / (y * y + 1.0)).uop(), z.uop()}, {{"x", random_array({7, 33}, 1)}, {"y", random_array({33}, 2)}}});
  }
  {
    auto& s = session();
    auto x = s.placeholder("x", {4, 6, 5});
    cs.push_back({"movement chain", {x.transpose({2, 0, 1}).slice(1, true, 1, true, 4).flip({0}).pad({1, 0, 2}, {0, 1, 0}).reshape({-1, 6}).max(0).uop()},
                  {{"x", random_array({4, 6, 5}, 3)}}});
  }
  {
    auto& s = session();
    auto x = s.placeholder("x", {2, 3, 300}), y = s.placeholder("y", {4, 200});
    cs.push_back({"softmax and norm", {(x * 0.5).softmax(2).uop(), (y / ((y * y).sum(1, true) / 200.0 + 1e-3).sqrt()).uop()},
                  {{"x", random_array({2, 3, 300}, 30)}, {"y", random_array({4, 200}, 32)}}, Trans});
  }
  {
    auto& s = session();
    auto x = s.placeholder("x", {5, 300}), y = s.placeholder("y", {300, 7});
    cs.push_back({"long reductions", {x.sum(1).uop(), x.max(1).uop(), y.sum(0).uop(), y.max(0).uop()},
                  {{"x", random_array({5, 300}, 5)}, {"y", random_array({300, 7}, 6)}}, Reorder});
  }
  {
    auto& s = session();
    auto q = s.placeholder("q", {2, 3, 40, 32}), k = s.placeholder("k", {2, 1, 48, 32});
    cs.push_back({"grouped heads", {ut::matmul(q, k.broadcast_to({2, 3, 48, 32}).swapaxes(2, 3)).uop()},
                  {{"q", random_array({2, 3, 40, 32}, 7)}, {"k", random_array({2, 1, 48, 32}, 8)}}, Reorder, 1});
  }
  const struct { const char* label; int64_t b, m, k, n; bool ta, tb, norm; int want; } mms[] = {
      {"mm 64x96x128", 1, 64, 96, 128, false, false, false, 1}, {"mm tails 37x45x50", 1, 37, 45, 50, false, false, false, 1},
      {"mm x@w^T", 1, 48, 64, 80, false, true, false, 1},       {"mm a^T@b", 1, 40, 24, 33, true, false, false, 1},
      {"mm a^T@b^T tails", 1, 41, 27, 35, true, true, false, 1}, {"mm batch 2x3", 6, 20, 24, 36, false, true, false, 1},
      {"mm norm->proj", 1, 32, 64, 96, false, true, true, 1},   {"mm thin M=6", 12, 6, 128, 256, false, true, false, 1},
      {"mm thin M=4", 1, 4, 32, 64, false, false, false, 1},    {"mm thin M=2", 1, 2, 32, 64, false, false, false, 0},
      {"mm thin K=4", 1, 32, 4, 64, false, false, false, 0}};
  for (const auto& c : mms) {
    auto& s = session();
    Shape fa = c.ta ? Shape{c.k, c.m} : Shape{c.m, c.k}, fb = c.tb ? Shape{c.n, c.k} : Shape{c.k, c.n};
    if (c.b > 1) { fa.insert(fa.begin(), {2, c.b / 2}); fb.insert(fb.begin(), {2, c.b / 2}); }
    auto a = s.placeholder("a", fa), b = s.placeholder("b", fb);
    const int64_t r = static_cast<int64_t>(fa.size());
    auto A = c.ta ? a.swapaxes(r - 1, r - 2) : a;
    auto B = c.tb ? b.swapaxes(r - 1, r - 2) : b;
    if (c.norm) A = A / ((A * A).sum(r - 1, true) / static_cast<double>(c.k) + 1e-3).sqrt();
    cs.push_back({c.label, {ut::matmul(A, B).uop()}, {{"a", random_array(fa, 10)}, {"b", random_array(fb, 11)}}, Reorder, c.want});
  }
  {
    auto& s = session();
    auto a = s.placeholder("a", {4, 2, 56, 24}), b = s.placeholder("b", {4, 2, 56, 1});
    cs.push_back({"mm batches by a column", {ut::matmul(a.swapaxes(2, 3), b).uop()}, {{"a", random_array({4, 2, 56, 24}, 12)}, {"b", random_array({4, 2, 56, 1}, 13)}}, Reorder});
  }
  {   // causal attention, two heads
    auto& s = session();
    const int64_t T = 64, D = 32;
    auto q = s.placeholder("q", {1, 2, T, D}), k = s.placeholder("k", {1, 2, T, D}), v = s.placeholder("v", {1, 2, T, D}), mask = s.placeholder("mask", {T, T});
    auto sc = ut::matmul(q, k.transpose({0, 1, 3, 2})) * (1.0 / std::sqrt(static_cast<double>(D))) + mask.reshape({1, 1, T, T});
    std::vector<double> mv;
    for (int64_t i = 0; i < T; i++)
      for (int64_t j = 0; j < T; j++) mv.push_back(j <= i ? 0.0 : -1e4);
    cs.push_back({"attention", {ut::matmul(sc.softmax(3), v).uop()},
                  {{"q", random_array({1, 2, T, D}, 40)}, {"k", random_array({1, 2, T, D}, 41)}, {"v", random_array({1, 2, T, D}, 42)},
                   {"mask", Array::from_doubles(DType::Float32, {T, T}, mv)}},
                  Trans, 2});
  }
  return cs;
}

// The largest |a - b| over the largest |b| that is finite; infinity when a NaN or an infinity is on one side only.
inline double rel_err(const Array& a, const Array& b) {
  double num = 0, den = 0;
  for (size_t i = 0; i < b.data.size(); i++) {
    const double x = is_float(a.dtype) ? a.data[i].f : static_cast<double>(a.data[i].i), y = is_float(b.dtype) ? b.data[i].f : static_cast<double>(b.data[i].i);
    if (!std::isfinite(x) || !std::isfinite(y)) {
      if (!(x == y || (std::isnan(x) && std::isnan(y)))) return INFINITY;
      continue;
    }
    num = std::max(num, std::fabs(x - y));
    den = std::max(den, std::fabs(y));
  }
  return den > 0 ? num / den : num;
}

inline bool same(const Array& a, const Array& b) {   // the same values (a zero's sign apart)
  if (a.dtype != b.dtype || a.shape != b.shape || a.data.size() != b.data.size()) return false;
  for (size_t i = 0; i < a.data.size(); i++)
    if (is_float(a.dtype) ? !(a.data[i].f == b.data[i].f || (std::isnan(a.data[i].f) && std::isnan(b.data[i].f))) : a.data[i].i != b.data[i].i) return false;
  return true;
}

}  // namespace device_cases
