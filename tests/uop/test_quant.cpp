// The int8 quantization operators QuantizeLinear, DequantizeLinear, MatMulInteger and QLinearMatMul of hir
// (nfcuop_hir.cpp: shape inference; nfcuop_lower.cpp: lowering to UOps). Split from test_nn.cpp so each translation
// unit compiles within the CI memory budget.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include "nfcuop_hir.hpp"

using namespace nfcuop;

static int checks = 0, failed = 0;
#define CHECK(cond)                                                                      \
  do {                                                                                   \
    checks++;                                                                            \
    if (!(cond)) { failed++; std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
  } while (0)
#define CHECK_ERR(expr, frag)                                                                                      \
  do {                                                                                                             \
    checks++;                                                                                                      \
    std::string msg_;                                                                                              \
    bool threw_ = false;                                                                                           \
    try { (void)(expr); } catch (const Error& e) { threw_ = true; msg_ = e.what(); }                               \
    if (!threw_ || msg_.find(frag) == std::string::npos) {                                                         \
      failed++;                                                                                                    \
      std::printf("FAIL %s:%d: %s: %s, expected an error containing \"%s\"\n", __FILE__, __LINE__, #expr,          \
                  threw_ ? ("error \"" + msg_ + "\"").c_str() : "no error", frag);                                 \
    }                                                                                                              \
  } while (0)

using V = std::vector<double>;
using hir::Attribute;
static const DType f32 = DType::Float32, f64 = DType::Float64, i32 = DType::Int32;
static Array arr(DType d, const Shape& s, const V& v) { return Array::from_doubles(d, s, v); }
static V vals(const Array& a) { V v; for (const Scalar& s : a.data) v.push_back(s.as_double()); return v; }
static int64_t prod(const Shape& s) { return numel(s); }
static V values_of(DType dt, const Shape& s, const V& raw) { return vals(arr(dt, s, raw)); }
static V rand_vec(int64_t n, unsigned seed) {
  V v;
  uint64_t s = 0x9E3779B97F4A7C15ull * (seed + 1);
  for (int64_t k = 0; k < n; k++) {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    v.push_back(static_cast<double>(s >> 11) / 9007199254740992.0 * 2 - 1);
  }
  return v;
}
// Calls f with every index of `shape` in row-major order.
static void each_index(const Shape& shape, const std::function<void(const Shape&)>& f) {
  Shape at(shape.size(), 0);
  for (;;) {
    f(at);
    size_t k = shape.size();
    while (k > 0 && ++at[k - 1] == shape[k - 1]) at[--k] = 0;
    if (k == 0) return;
  }
}
static int64_t flat(const Shape& shape, const Shape& at) {
  int64_t f = 0;
  for (size_t k = 0; k < shape.size(); k++) f = f * shape[k] + at[k];
  return f;
}

// The value `id` of `g`, lowered to UOps and evaluated by the interpreter, with the graph's inputs fed from `feeds`.
static Array run(const hir::Graph& g, int id, const std::map<std::string, Array>& feeds) {
  ut::Session u;
  hir::Lowerer low(g, u);
  return u.eval(low.get(id), feeds);
}

// The same dtype, shape and bits (NaN equals NaN, -0.0 is not 0.0).
static bool same(const Array& a, const Array& b) {
  if (a.dtype != b.dtype || a.shape != b.shape || a.data.size() != b.data.size()) return false;
  for (size_t k = 0; k < a.data.size(); k++) {
    if (is_float(a.dtype)) {
      const double x = a.data[k].f, y = b.data[k].f;
      if (std::isnan(x) || std::isnan(y)) { if (!(std::isnan(x) && std::isnan(y))) return false; }
      else if (x != y || std::signbit(x) != std::signbit(y)) return false;
    } else if (a.data[k].i != b.data[k].i) {
      return false;
    }
  }
  return true;
}

// (c) export -> import -> export: the same bytes, and the values of the re-imported graph equal `want` bit for bit.
static void round_trip(const hir::Graph& g, const std::vector<int>& outs, const std::map<std::string, Array>& feeds, const std::vector<Array>& want) {
  std::string bytes = g.to_onnx(outs);
  std::vector<int> outs2;
  hir::Graph g2 = hir::Graph::from_onnx(bytes, &outs2);
  CHECK(outs2.size() == outs.size());
  CHECK(g2.to_onnx(outs2) == bytes);
  for (size_t k = 0; k < outs.size() && k < want.size(); k++) CHECK(same(run(g2, outs2[k], feeds), want[k]));
}
// ---- the int8 quantization operators: QuantizeLinear, DequantizeLinear, MatMulInteger, QLinearMatMul ----

static const DType i8 = DType::Int8;

// int8 values from rand_vec, -128..127, with the extremes every few elements
static V int8_vec(int64_t n, unsigned seed) {
  V v = rand_vec(n, seed);
  for (size_t k = 0; k < v.size(); k++) v[k] = k % 7 == 3 ? -128 : k % 7 == 5 ? 127 : std::min(127.0, std::floor((v[k] + 1) * 128));
  return v;
}
static double sat8(double r) { return r < -128 ? -128 : r > 127 ? 127 : r; }
// QuantizeLinear-13 of one element: x / scale in float32, rounded to nearest with ties to even (nearbyint in the default mode),
// plus the zero point, saturated
static double quant_ref(double x, double s, double zp) { return sat8(std::nearbyint(static_cast<double>(static_cast<float>(x) / static_cast<float>(s))) + zp); }

// The C backend's bits equal the interpreter's
static void c_same(const hir::Graph& g, int y, const std::map<std::string, Array>& feeds) {
  Array want = run(g, y, feeds);
  ut::Session u;
  u.backend = ut::Session::Backend::C;
  hir::Lowerer low(g, u);
  CHECK(same(u.eval(low.get(y), feeds), want));
}

static void shapes_quant() {
  hir::Graph g;
  int x = g.add_input("x", f32, {2, 3, 4}), s = g.add_initializer("s", arr(f32, {}, {0.5})), z = g.add_initializer("z", arr(i8, {}, {1}));
  int s3 = g.add_initializer("s3", arr(f32, {3}, {1, 2, 3})), z3 = g.add_initializer("z3", arr(i8, {3}, {0, 1, 2}));
  int s4 = g.add_initializer("s4", arr(f32, {4}, {1, 2, 3, 4})), z4 = g.add_initializer("z4", arr(i8, {4}, {0, 1, 2, 3}));
  int s1 = g.add_initializer("s1", arr(f32, {1}, {0.25})), z1 = g.add_initializer("z1", arr(i8, {1}, {-1}));
  // QuantizeLinear: int8 of x's shape; per tensor (a scalar or one element) or per axis (axis 1 by default, or given)
  int q = g.add_node("QuantizeLinear", {x, s, z});
  CHECK(g.value(q).dtype == i8 && g.value(q).shape == (Shape{2, 3, 4}));
  CHECK(g.value(g.add_node("QuantizeLinear", {x, s3, z3})).dtype == i8);
  CHECK(g.value(g.add_node("QuantizeLinear", {x, s4, z4}, {Attribute::Int("axis", -1)})).shape == (Shape{2, 3, 4}));
  CHECK(g.value(g.add_node("QuantizeLinear", {x, s1, z1}, {Attribute::Int("axis", 2)})).dtype == i8);
  CHECK_ERR(g.add_node("QuantizeLinear", {x, s4, z4}), "does not match the size 3 of axis 1");
  CHECK_ERR(g.add_node("QuantizeLinear", {x, s3, z3}, {Attribute::Int("axis", 3)}), "out of range");
  CHECK_ERR(g.add_node("QuantizeLinear", {x, s}), "uint8");                             // no zero point: uint8 output
  CHECK_ERR(g.add_node("QuantizeLinear", {x, s, s}), "the zero point must be int8");
  CHECK_ERR(g.add_node("QuantizeLinear", {x, s3, z}), "same shape");
  CHECK_ERR(g.add_node("QuantizeLinear", {x, s, z}, {Attribute::Int("saturate", 1)}), "attribute saturate is not supported");
  CHECK_ERR(g.add_node("QuantizeLinear", {x, s, z}, {Attribute::Int("block_size", 2)}), "opsets 19 and 21");
  CHECK_ERR(g.add_node("QuantizeLinear", {g.add_input("xd", f64, {2}), s, z}), "x must be float32, got float64");
  CHECK_ERR(g.add_node("QuantizeLinear", {g.add_input("xi", i32, {2}), s, z}), "int32 x is not supported");
  CHECK_ERR(g.add_node("QuantizeLinear", {x, g.add_initializer("", arr(f64, {}, {0.5})), z}), "the scale must be float32");
  CHECK_ERR(g.add_node("QuantizeLinear", {x, g.add_initializer("", arr(f32, {3, 1}, {1, 2, 3})), z}), "must be a scalar (per tensor) or 1-D");
  // DequantizeLinear: float32; an int32 x has no zero point (or a constant 0)
  int dq = g.add_node("DequantizeLinear", {q, s, z});
  CHECK(g.value(dq).dtype == f32 && g.value(dq).shape == (Shape{2, 3, 4}));
  CHECK(g.value(g.add_node("DequantizeLinear", {q, s3})).dtype == f32);
  int xi = g.add_input("x32", i32, {5});
  CHECK(g.value(g.add_node("DequantizeLinear", {xi, s})).dtype == f32);
  CHECK(g.value(g.add_node("DequantizeLinear", {xi, s, g.add_initializer("", arr(i32, {}, {0}))})).dtype == f32);
  CHECK_ERR(g.add_node("DequantizeLinear", {xi, s, g.add_initializer("", arr(i32, {}, {3}))}), "an int32 x has no zero point");
  CHECK_ERR(g.add_node("DequantizeLinear", {q, s, g.add_initializer("", arr(i32, {}, {0}))}), "the zero point must be int8");
  CHECK_ERR(g.add_node("DequantizeLinear", {x, s}), "x must be int8 or int32, got float32 (uint8 has no nfcuop dtype)");
  // MatMulInteger: int32 of MatMul's shape; zero points per tensor, per row of A ([M]) or per column of B ([N])
  int a = g.add_input("a", i8, {3, 4}), b = g.add_input("b", i8, {4, 5}), ab = g.add_input("ab", i8, {2, 3, 4});
  int zm = g.add_initializer("zm", arr(i8, {3}, {1, 2, 3})), zn = g.add_initializer("zn", arr(i8, {5}, {1, 2, 3, 4, 5}));
  int mi = g.add_node("MatMulInteger", {a, b, z, z});
  CHECK(g.value(mi).dtype == i32 && g.value(mi).shape == (Shape{3, 5}));
  CHECK(g.value(g.add_node("MatMulInteger", {a, b})).shape == (Shape{3, 5}));
  CHECK(g.value(g.add_node("MatMulInteger", {a, b, zm, zn})).shape == (Shape{3, 5}));
  CHECK(g.value(g.add_node("MatMulInteger", {ab, b, -1, zn})).shape == (Shape{2, 3, 5}));
  CHECK_ERR(g.add_node("MatMulInteger", {ab, b, zm}), "for a 2-D operand, 1-D of its rows count");
  CHECK_ERR(g.add_node("MatMulInteger", {a, b, zn}), "a_zero_point must be a scalar or");
  CHECK_ERR(g.add_node("MatMulInteger", {a, b, -1, zm}), "b_zero_point must be a scalar or");
  CHECK_ERR(g.add_node("MatMulInteger", {a, a}), "do not align");
  CHECK_ERR(g.add_node("MatMulInteger", {a, g.add_input("b1", i8, {4})}), "at least 2-D");
  CHECK_ERR(g.add_node("MatMulInteger", {g.add_input("a32", i32, {3, 4}), b}), "A must be int8, got int32 (uint8 has no nfcuop dtype)");
  CHECK_ERR(g.add_node("MatMulInteger", {a, b, s}), "a_zero_point must be int8");
  // QLinearMatMul: int8; a per tensor or per row, b per tensor or per column, y per tensor
  int ql = g.add_node("QLinearMatMul", {a, s, z, b, s, z, s, z});
  CHECK(g.value(ql).dtype == i8 && g.value(ql).shape == (Shape{3, 5}));
  int sn = g.add_initializer("sn", arr(f32, {5}, {1, 2, 3, 4, 5}));
  CHECK(g.value(g.add_node("QLinearMatMul", {a, s, z, b, sn, zn, s, z})).shape == (Shape{3, 5}));
  CHECK_ERR(g.add_node("QLinearMatMul", {a, s, z, b, sn, z, s, z}), "same shape");
  CHECK_ERR(g.add_node("QLinearMatMul", {a, s, z, b, s, z, sn, zn}), "y_scale must be a scalar");
  CHECK_ERR(g.add_node("QLinearMatMul", {a, s, z, b, s, z, s}), "expects 8 inputs");
}

static void quant_check() {
  {  // QuantizeLinear per tensor, by hand: ties to even (0.5 -> 0, 1.5 -> 2, 2.5 -> 2), saturation, the zero point added before it
    const V xv{0.25, 0.75, 1.25, -0.25, -0.75, 63.75, 64, -64.25, 100, -100};
    const V want0{0, 2, 2, 0, -2, 127, 127, -128, 127, -128}, want3{-3, -1, -1, -3, -5, 125, 125, -128, 127, -128};
    for (int zp : {0, -3}) {
      hir::Graph g;
      int x = g.add_input("x", f32, {10});
      int y = g.add_node("QuantizeLinear", {x, g.add_initializer("s", arr(f32, {}, {0.5})), g.add_initializer("z", arr(i8, {}, {static_cast<double>(zp)}))}, {}, "y");
      std::map<std::string, Array> feeds{{"x", arr(f32, {10}, xv)}};
      Array got = run(g, y, feeds);
      CHECK(got.dtype == i8 && vals(got) == (zp == 0 ? want0 : want3));
      round_trip(g, {y}, feeds, {got});
      c_same(g, y, feeds);
    }
    // NaN (undefined in ONNX) gives -128 whatever the zero point, as in onnxruntime; infinities saturate
    hir::Graph g;
    int x = g.add_input("x", f32, {4});
    int y = g.add_node("QuantizeLinear", {x, g.add_initializer("s", arr(f32, {}, {0.5})), g.add_initializer("z", arr(i8, {}, {5}))});
    const double inf = std::numeric_limits<double>::infinity();
    std::map<std::string, Array> feeds{{"x", arr(f32, {4}, {std::nan(""), 1, inf, -inf})}};
    CHECK(vals(run(g, y, feeds)) == (V{-128, 7, 127, -128}));
    c_same(g, y, feeds);
  }
  {  // DequantizeLinear by hand: (x - zp) * scale; int32 x (no zero point) beyond int8
    hir::Graph g;
    int x = g.add_input("x", i8, {5});
    int y = g.add_node("DequantizeLinear", {x, g.add_initializer("s", arr(f32, {}, {0.5})), g.add_initializer("z", arr(i8, {}, {-1}))}, {}, "y");
    int x32 = g.add_input("x32", i32, {2});
    int y32 = g.add_node("DequantizeLinear", {x32, g.add_initializer("s32", arr(f32, {1}, {0.25}))}, {}, "y32");
    std::map<std::string, Array> feeds{{"x", arr(i8, {5}, {-128, -1, 0, 1, 127})}, {"x32", arr(i32, {2}, {100000, -7})}};
    Array got = run(g, y, feeds), got32 = run(g, y32, feeds);
    CHECK(got.dtype == f32 && vals(got) == (V{-63.5, 0, 0.5, 1, 64}));
    CHECK(vals(got32) == (V{25000, -1.75}));
    round_trip(g, {y, y32}, feeds, {got, got32});
    c_same(g, y, feeds);
    c_same(g, y32, feeds);
  }
  // per axis, on (2, 3, 4) along each axis: the reference loops over the elements; the zero point is an input or an initializer
  for (int64_t axis : {0, 1, -1, 2}) {
    const Shape xs{2, 3, 4};
    const int64_t ax = axis < 0 ? axis + 3 : axis, C = xs[static_cast<size_t>(ax)];
    V sv, zv;
    for (int64_t c = 0; c < C; c++) { sv.push_back(0.03125 * static_cast<double>(c + 1) + 0.001 * static_cast<double>(c)); zv.push_back(static_cast<double>(3 * c - 4)); }
    sv = values_of(f32, {C}, sv);
    V xv = values_of(f32, xs, rand_vec(24, 31 + static_cast<unsigned>(ax)));
    for (double& v : xv) v *= 3;
    for (bool zp_input : {false, true}) {
      hir::Graph g;
      int x = g.add_input("x", f32, xs), s = g.add_initializer("s", arr(f32, {C}, sv));
      int z;
      if (zp_input) z = g.add_input("z", i8, {C});
      else z = g.add_initializer("z", arr(i8, {C}, zv));
      int q = g.add_node("QuantizeLinear", {x, s, z}, {Attribute::Int("axis", axis)}, "q");
      int d = g.add_node("DequantizeLinear", {q, s, z}, {Attribute::Int("axis", axis)}, "d");
      V wq, wd;
      each_index(xs, [&](const Shape& at) {
        const size_t c = static_cast<size_t>(at[static_cast<size_t>(ax)]);
        const double qv = quant_ref(xv[static_cast<size_t>(flat(xs, at))], sv[c], zv[c]);
        wq.push_back(qv);
        wd.push_back(static_cast<float>(static_cast<float>(qv - zv[c]) * static_cast<float>(sv[c])));
      });
      std::map<std::string, Array> feeds{{"x", arr(f32, xs, xv)}};
      if (zp_input) feeds["z"] = arr(i8, {C}, zv);
      Array gq = run(g, q, feeds), gd = run(g, d, feeds);
      CHECK(gq.dtype == i8 && vals(gq) == wq);
      CHECK(gd.dtype == f32 && vals(gd) == wd);
      round_trip(g, {q, d}, feeds, {gq, gd});
      c_same(g, q, feeds);
      c_same(g, d, feeds);
    }
  }
  {  // MatMulInteger by hand: [[1,2],[3,4]] @ [[5,6],[7,8]], and with zero points 1 and 2: [[0,1],[2,3]] @ [[3,4],[5,6]]
    hir::Graph g;
    int a = g.add_input("a", i8, {2, 2}), b = g.add_input("b", i8, {2, 2});
    int y = g.add_node("MatMulInteger", {a, b}, {}, "y");
    int yz = g.add_node("MatMulInteger", {a, b, g.add_initializer("za", arr(i8, {}, {1})), g.add_initializer("zb", arr(i8, {1}, {2}))}, {}, "yz");
    std::map<std::string, Array> feeds{{"a", arr(i8, {2, 2}, {1, 2, 3, 4})}, {"b", arr(i8, {2, 2}, {5, 6, 7, 8})}};
    Array gy = run(g, y, feeds), gz = run(g, yz, feeds);
    CHECK(gy.dtype == i32 && vals(gy) == (V{19, 22, 43, 50}));
    CHECK(vals(gz) == (V{5, 6, 21, 26}));
    round_trip(g, {y, yz}, feeds, {gy, gz});
  }
  // MatMulInteger against loops over int8 extremes: zero points none, per tensor (runtime or constant), per row / column; batches
  struct MCase { Shape as, bs; int za, zb; };   // za/zb: 0 none, 1 scalar constant, 2 scalar input, 3 per row / column, 4 zero constant
  for (const MCase& c : {MCase{{3, 8}, {8, 5}, 0, 0}, MCase{{3, 8}, {8, 5}, 1, 2}, MCase{{4, 12}, {12, 6}, 3, 3}, MCase{{2, 3, 8}, {8, 4}, 2, 3},
                         MCase{{3, 8}, {2, 8, 4}, 4, 1}, MCase{{5, 16}, {16, 33}, 3, 0}}) {
    const int64_t M = c.as[c.as.size() - 2], K = c.as.back(), N = c.bs.back();
    const int64_t BA = prod(c.as) / (M * K), BB = prod(c.bs) / (K * N), BT = std::max(BA, BB);
    const V av = int8_vec(prod(c.as), 41), bv = int8_vec(prod(c.bs), 42);
    hir::Graph g;
    int a = g.add_input("a", i8, c.as), b = g.add_input("b", i8, c.bs);
    std::map<std::string, Array> feeds{{"a", arr(i8, c.as, av)}, {"b", arr(i8, c.bs, bv)}};
    V za(static_cast<size_t>(M), 0), zb(static_cast<size_t>(N), 0);
    auto zero_point = [&](int kind, V& z, int64_t count, const char* nm, double v0) {
      if (kind == 0) return -1;
      if (kind == 4) return g.add_initializer(nm, arr(i8, {}, {0}));
      if (kind == 3) {
        for (int64_t k = 0; k < count; k++) z[static_cast<size_t>(k)] = static_cast<double>((k * 37 + 11) % 256 - 128);
        return g.add_initializer(nm, arr(i8, {count}, z));
      }
      for (double& x : z) x = v0;
      if (kind == 1) return g.add_initializer(nm, arr(i8, {}, {v0}));
      feeds[nm] = arr(i8, {}, {v0});
      return g.add_input(nm, i8, {});
    };
    int iza = zero_point(c.za, za, M, "za", -128), izb = zero_point(c.zb, zb, N, "zb", 127);
    std::vector<int> ins{a, b, iza, izb};
    while (ins.back() < 0) ins.pop_back();
    int y = g.add_node("MatMulInteger", ins, {}, "y");
    V want;
    for (int64_t t = 0; t < BT; t++)
      for (int64_t m = 0; m < M; m++)
        for (int64_t n = 0; n < N; n++) {
          int64_t s = 0;
          for (int64_t k = 0; k < K; k++)
            s += static_cast<int64_t>(av[static_cast<size_t>((BA == 1 ? 0 : t) * M * K + m * K + k)] - za[static_cast<size_t>(m)]) *
                 static_cast<int64_t>(bv[static_cast<size_t>((BB == 1 ? 0 : t) * K * N + k * N + n)] - zb[static_cast<size_t>(n)]);
          want.push_back(static_cast<double>(s));
        }
    Array got = run(g, y, feeds);
    CHECK(got.dtype == i32 && vals(got) == want);
    round_trip(g, {y}, feeds, {got});
    c_same(g, y, feeds);
  }
  // QLinearMatMul: by hand (acc 8 at multiplier 1 plus -2; acc 5 at multiplier 0.5 is 2.5, which rounds to 2), then against loops
  {
    hir::Graph g;
    int a = g.add_input("a", i8, {1, 2}), b = g.add_input("b", i8, {2, 2});
    auto F = [&](double v) { return g.add_initializer("", arr(f32, {}, {v})); };
    auto Z = [&](double v) { return g.add_initializer("", arr(i8, {}, {v})); };
    int y = g.add_node("QLinearMatMul", {a, F(0.5), Z(0), b, F(0.25), Z(1), F(0.125), Z(-2)}, {}, "y");
    int y2 = g.add_node("QLinearMatMul", {a, F(0.5), Z(0), b, F(0.25), Z(1), F(0.25), Z(0)}, {}, "y2");
    std::map<std::string, Array> feeds{{"a", arr(i8, {1, 2}, {2, 4})}, {"b", arr(i8, {2, 2}, {1, 2, 3, 1})}};   // acc: [8, 2*1+4*0 = 2]
    Array gy = run(g, y, feeds), gy2 = run(g, y2, feeds);
    CHECK(gy.dtype == i8 && vals(gy) == (V{6, 0}));           // 8 - 2, 2 - 2
    CHECK(vals(gy2) == (V{4, 1}));                            // 8 * 0.5, 2 * 0.5
    feeds["a"] = arr(i8, {1, 2}, {5, 0});                     // acc: [0, 5]; times 0.5: 0 and 2.5 -> 2
    CHECK(vals(run(g, y2, feeds)) == (V{0, 2}));
    round_trip(g, {y, y2}, feeds, {run(g, y, feeds), run(g, y2, feeds)});
  }
  for (bool per_column : {false, true}) {
    const int64_t M = 4, K = 12, N = 6;
    const V av = int8_vec(M * K, 51), bv = int8_vec(K * N, 52);
    V bs(static_cast<size_t>(N), 0.0125), bz(static_cast<size_t>(N), -3);
    if (per_column)
      for (int64_t n = 0; n < N; n++) { bs[static_cast<size_t>(n)] = 0.003 * static_cast<double>(n + 1); bz[static_cast<size_t>(n)] = static_cast<double>(n * 20 - 50); }
    bs = values_of(f32, {N}, bs);
    const double as_ = values_of(f32, {}, {0.02})[0], ys = values_of(f32, {}, {0.7})[0], az = 7, yz = -5;
    hir::Graph g;
    int a = g.add_input("a", i8, {M, K}), b = g.add_input("b", i8, {K, N});
    int sb, zb;
    if (per_column) {
      sb = g.add_initializer("sb", arr(f32, {N}, bs));
      zb = g.add_initializer("zb", arr(i8, {N}, bz));
    } else {
      sb = g.add_initializer("sb", arr(f32, {}, {bs[0]}));
      zb = g.add_input("zb", i8, {});
    }
    int y = g.add_node("QLinearMatMul", {a, g.add_initializer("sa", arr(f32, {}, {as_})), g.add_initializer("za", arr(i8, {}, {az})), b, sb, zb,
                                         g.add_initializer("sy", arr(f32, {}, {ys})), g.add_initializer("zy", arr(i8, {}, {yz}))}, {}, "y");
    V want;
    for (int64_t m = 0; m < M; m++)
      for (int64_t n = 0; n < N; n++) {
        int64_t acc = 0;
        for (int64_t k = 0; k < K; k++) acc += static_cast<int64_t>(av[static_cast<size_t>(m * K + k)] - az) * static_cast<int64_t>(bv[static_cast<size_t>(k * N + n)] - bz[static_cast<size_t>(n)]);
        const float mult = static_cast<float>(as_) * static_cast<float>(bs[static_cast<size_t>(n)]) / static_cast<float>(ys);
        want.push_back(sat8(std::nearbyint(static_cast<double>(static_cast<float>(acc) * mult)) + yz));
      }
    std::map<std::string, Array> feeds{{"a", arr(i8, {M, K}, av)}, {"b", arr(i8, {K, N}, bv)}};
    if (!per_column) feeds["zb"] = arr(i8, {}, {-3});
    Array got = run(g, y, feeds);
    CHECK(got.dtype == i8 && vals(got) == want);
    round_trip(g, {y}, feeds, {got});
    c_same(g, y, feeds);
  }
}
static std::string json_array(const Array& a) {
  std::string o = "{\"dtype\":\"" + std::string(name(a.dtype)) + "\",\"shape\":[";
  for (size_t k = 0; k < a.shape.size(); k++) o += (k ? "," : "") + std::to_string(a.shape[k]);
  o += "],\"data\":[";
  for (size_t k = 0; k < a.data.size(); k++) {
    char buf[64];
    if (is_float(a.dtype)) std::snprintf(buf, sizeof buf, "%.17g", a.data[k].f);
    else std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(a.data[k].i));
    std::string num = buf;
    if (num == "nan" || num == "-nan") num = "null";
    else if (num == "inf") num = "1e999";
    else if (num == "-inf") num = "-1e999";
    o += (k ? "," : "") + num;
  }
  return o + "]}";
}

// DIR/<name>.onnx (the graph's outputs `outs`, named as their values) and DIR/<name>.json (the inputs and what the interpreter computes)
static void emit(const std::string& dir, const std::string& model, const hir::Graph& g, const std::vector<int>& outs, const std::map<std::string, Array>& feeds) {
  std::ofstream f(dir + "/" + model + ".onnx", std::ios::binary);
  const std::string bytes = g.to_onnx(outs, model);
  f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  std::string j = "{\"inputs\":{";
  bool first = true;
  for (const auto& kv : feeds) { j += (first ? "" : ",") + ("\"" + kv.first + "\":" + json_array(kv.second)); first = false; }
  j += "},\"outputs\":{";
  first = true;
  for (int o : outs) { j += (first ? "" : ",") + ("\"" + g.value(o).name + "\":" + json_array(run(g, o, feeds))); first = false; }
  std::ofstream(dir + "/" + model + ".json") << j << "}}";
}
static void write_models(const std::string& dir) {
  {  // QuantizeLinear per tensor (ties, saturation, NaN and infinities) and per axis, DequantizeLinear of both; an int32 DequantizeLinear (a bias)
    hir::Graph g;
    int t = g.add_input("t", f32, {13});
    int qt = g.add_node("QuantizeLinear", {t, g.add_initializer("st", arr(f32, {}, {0.5})), g.add_initializer("zt", arr(i8, {}, {-3}))}, {}, "qt");
    int dt = g.add_node("DequantizeLinear", {qt, g.add_initializer("st2", arr(f32, {}, {0.25})), g.add_initializer("zt2", arr(i8, {}, {2}))}, {}, "dt");
    int x = g.add_input("x", f32, {2, 3, 4});
    int sa = g.add_initializer("sa", arr(f32, {3}, {0.02, 0.03125, 0.011})), za = g.add_input("za", i8, {3});
    int qa = g.add_node("QuantizeLinear", {x, sa, za}, {}, "qa");
    int da = g.add_node("DequantizeLinear", {qa, sa, za}, {}, "da");
    int sl = g.add_initializer("sl", arr(f32, {4}, {0.01, 0.02, 0.04, 0.08})), zl = g.add_initializer("zl", arr(i8, {4}, {0, 10, -10, 127}));
    int ql = g.add_node("QuantizeLinear", {x, sl, zl}, {Attribute::Int("axis", -1)}, "ql");
    int bias = g.add_input("bias", i32, {4});
    int db = g.add_node("DequantizeLinear", {bias, g.add_initializer("sbias", arr(f32, {}, {0.0004})), g.add_initializer("zbias", arr(i32, {}, {0}))}, {}, "db");
    V xv = values_of(f32, {2, 3, 4}, rand_vec(24, 111));
    for (double& v : xv) v *= 2;
    emit(dir, "fwd_quant", g, {qt, dt, qa, da, ql, db},
         {{"t", arr(f32, {13}, {0.25, 0.75, 1.25, -0.25, -0.75, 63.75, 64, -64.25, 100, -100, std::nan(""), 1.0 / 0.0, -1.0 / 0.0})}, {"x", arr(f32, {2, 3, 4}, xv)},
          {"za", arr(i8, {3}, {0, -7, 25})}, {"bias", arr(i32, {4}, {123456, -98765, 0, 7})}});
  }
  {  // MatMulInteger: zero points as inputs (per tensor), and none; B's per column (a constant) in a second node
    hir::Graph g;
    int a = g.add_input("a", i8, {2, 3, 16}), b = g.add_input("b", i8, {16, 5}), za = g.add_input("za", i8, {}), zb = g.add_input("zb", i8, {});
    int y = g.add_node("MatMulInteger", {a, b, za, zb}, {}, "mmi");
    int y0 = g.add_node("MatMulInteger", {a, b}, {}, "mmi0");
    int a2 = g.add_input("a2", i8, {3, 16});
    int yc = g.add_node("MatMulInteger", {a2, b, g.add_initializer("za2", arr(i8, {}, {-5})), g.add_initializer("zbc", arr(i8, {5}, {1, -2, 3, 127, -128}))}, {}, "mmic");
    emit(dir, "fwd_matmulinteger", g, {y, y0, yc}, {{"a", arr(i8, {2, 3, 16}, int8_vec(96, 121))}, {"b", arr(i8, {16, 5}, int8_vec(80, 122))},
                                                    {"za", arr(i8, {}, {-128})}, {"zb", arr(i8, {}, {127})}, {"a2", arr(i8, {3, 16}, int8_vec(48, 123))}});
  }
  {  // QLinearMatMul per tensor, and with B per column
    hir::Graph g;
    int a = g.add_input("a", i8, {4, 12}), b = g.add_input("b", i8, {12, 6});
    auto F = [&](double v) { return g.add_initializer("", arr(f32, {}, {v})); };
    auto Z = [&](double v) { return g.add_initializer("", arr(i8, {}, {v})); };
    int y = g.add_node("QLinearMatMul", {a, F(0.02), Z(7), b, F(0.0125), Z(-3), F(0.7), Z(-5)}, {}, "qmm");
    int yc = g.add_node("QLinearMatMul", {a, F(0.02), Z(7), b, g.add_initializer("sbc", arr(f32, {6}, {0.003, 0.006, 0.009, 0.012, 0.015, 0.018})),
                                          g.add_initializer("zbc", arr(i8, {6}, {-50, -30, -10, 10, 30, 50})), F(0.05), Z(1)}, {}, "qmmc");
    emit(dir, "fwd_qlinearmatmul", g, {y, yc}, {{"a", arr(i8, {4, 12}, int8_vec(48, 131))}, {"b", arr(i8, {12, 6}, int8_vec(72, 132))}});
  }
}

int main(int argc, char** argv) {
  shapes_quant();
  quant_check();
  if (argc > 1) write_models(argv[1]);
  if (failed) { std::printf("%d of %d checks FAILED\n", failed, checks); return 1; }
  std::printf("%d checks passed\n", checks);
  return 0;
}
