// nfcxx::TensorCoreMatMul: inference, the reference evaluation by the model of the tensor cores, and the choice of formats. The CUDA
// kernel is in nfcuop_tensor_core_cuda.cpp. See nfcuop_tensor_core.hpp.
#include "nfcuop_tensor_core.hpp"

#include <algorithm>
#include <cmath>
#include <set>

#include "../cuda/nfcxx_tensor_core.h"

namespace nfcuop {

namespace {

const char* const kFormats[] = {"bf16", "f16", "tf32", "tf32x2"};

std::string format_of(const hir::Node& n) {
  const hir::Attribute* a = n.attr("format");
  if (a && a->kind == hir::AttrKind::String)
    for (const char* f : kFormats) if (a->s == f) return f;
  throw Error("TensorCoreMatMul: the attribute format is bf16, f16, tf32 or tf32x2");
}

// The bits of x rounded to nearest even in a format of the model (f16's exponent has 5 bits; the others have Float32's 8)
uint32_t round_to(float x, const nfcxx_tc::Format& f) {
  const uint32_t u = nfcxx_tc::to_bits(x), sign = u >> 31 << (f.exp + f.man), top = (1u << f.exp) - 1;
  if ((u & 0x7fffffffu) > 0x7f800000u) return sign | top << f.man | 1u << (f.man - 1);
  if (f.exp == 8) {
    const int cut = 23 - f.man;
    const uint32_t m = u & 0x7fffffffu, half = 1u << (cut - 1), rest = m & ((1u << cut) - 1);
    return sign | ((m >> cut) + (rest > half || (rest == half && (m >> cut & 1))));   // a carry into the exponent is right, up to inf
  }
  if (std::isinf(x)) return sign | top << f.man;
  int e;
  std::frexp(x, &e);   // |x| in [2^(e-1), 2^e)
  const int bias = (1 << (f.exp - 1)) - 1, unit = std::max(e - 1, 1 - bias) - f.man;
  const double q = std::nearbyint(std::ldexp(std::fabs(static_cast<double>(x)), -unit));   // the default rounding mode
  if (x == 0 || q == 0) return sign;
  const uint32_t m = static_cast<uint32_t>(q), biased = static_cast<uint32_t>(std::max(e - 1, 1 - bias) + bias - 1);
  return sign | std::min((biased << f.man) + m, top << f.man);   // m has its leading bit unless subnormal: it adds 1 to the exponent
}

float tf32_value(uint32_t bits) { return nfcxx_tc::from_bits(bits << 13); }

// The model's product. a: [M, K], b: [K, N], row-major
std::vector<float> product(const std::vector<float>& a, const std::vector<float>& b, int64_t M, int64_t K, int64_t N, const std::string& format) {
  using namespace nfcxx_tc;
  const Format f = format == "bf16" ? kBF16 : format == "f16" ? kF16 : kTF32;
  const int64_t terms = f.man == 10 && f.exp == 8 ? 8 : 16, padded = (K + terms - 1) / terms * terms;
  const bool split = format == "tf32x2";
  // parts[0]: the operand in the format; parts[1]: what is left of it. A's rows and B's columns, padded with zeros
  auto parts = [&](const std::vector<float>& x, int64_t rows, bool columns, bool low) {
    std::vector<uint32_t> r(static_cast<size_t>(rows * padded), 0);
    for (int64_t i = 0; i < rows; i++)
      for (int64_t k = 0; k < K; k++) {
        const float v = x[static_cast<size_t>(columns ? k * N + i : i * K + k)];
        uint32_t q = round_to(v, f);
        if (low) { const float hi = tf32_value(q); q = std::isfinite(v) && std::isfinite(hi) ? round_to(v - hi, f) : 0; }
        r[static_cast<size_t>(i * padded + k)] = q;
      }
    return r;
  };
  const std::vector<uint32_t> ah = parts(a, M, false, false), bh = parts(b, N, true, false);
  std::vector<uint32_t> al, bl;
  if (split) { al = parts(a, M, false, true); bl = parts(b, N, true, true); }
  std::vector<float> c(static_cast<size_t>(M * N));
  for (int64_t i = 0; i < M; i++)
    for (int64_t j = 0; j < N; j++) {
      float d = 0;
      for (int pass = split ? 0 : 2; pass < 3; pass++) {
        const uint32_t *x = (pass == 0 ? al : ah).data() + i * padded, *y = (pass == 1 ? bl : bh).data() + j * padded;
        for (int64_t k = 0; k < padded; k += terms) d = dot(x + k, y + k, static_cast<int>(terms), d, f, kBlackwell);
      }
      c[static_cast<size_t>(i * N + j)] = d;
    }
  return c;
}

std::vector<float> floats(const Array& a) {
  std::vector<float> v;
  v.reserve(a.data.size());
  for (const Scalar& s : a.data) v.push_back(static_cast<float>(s.f));
  return v;
}

}  // namespace

void register_tensor_core() {
  hir::CustomOp op;
  op.infer = [](const hir::Node& n, const std::vector<hir::TensorType>& in) -> std::vector<hir::TensorType> {
    format_of(n);
    if (in.size() != 2 || in[0].dtype != DType::Float32 || in[1].dtype != DType::Float32 || in[0].shape.size() != 2 || in[1].shape.size() != 2 || in[0].shape[1] != in[1].shape[0])
      throw Error("TensorCoreMatMul: takes two Float32 matrices, [M, K] and [K, N]");
    return {{DType::Float32, {in[0].shape[0], in[1].shape[1]}}};
  };
  op.eval = [](const hir::Node& n, const std::vector<Array>& in) -> std::vector<Array> {
    const int64_t M = in[0].shape[0], K = in[0].shape[1], N = in[1].shape[1];
    Array out(DType::Float32, {M, N}, {});
    for (float x : product(floats(in[0]), floats(in[1]), M, K, N, format_of(n))) out.data.push_back(Scalar::from_double(DType::Float32, x));
    return {out};
  };
  hir::register_custom_op("nfcxx", "TensorCoreMatMul", op);
}

hir::Graph use_tensor_cores(const hir::Graph& g, const std::vector<int>& outputs, const std::map<std::string, Array>& feeds, double tolerance, std::vector<TensorCoreError>* report) {
  register_tensor_core();
  std::set<int> need(outputs.begin(), outputs.end());
  std::vector<int> products;
  for (size_t k = g.nodes().size(); k-- > 0;) {
    const hir::Node& n = g.nodes()[k];
    if (std::none_of(n.outputs.begin(), n.outputs.end(), [&](int o) { return need.count(o) != 0; })) continue;
    for (int in : n.inputs) if (in >= 0) need.insert(in);
    if (n.domain.empty() && n.op == "MatMul" && g.value(n.inputs[0]).dtype == DType::Float32 && g.value(n.inputs[0]).shape.size() == 2 && g.value(n.inputs[1]).shape.size() == 2)
      products.push_back(static_cast<int>(k));
  }
  std::reverse(products.begin(), products.end());
  std::map<int, std::string> chosen;
  if (!products.empty()) {
    // the operands and the result of every product, as the graph computes them now
    hir::Graph probe = g;
    std::vector<int> want;
    for (int k : products) {
      const hir::Node& n = g.nodes()[static_cast<size_t>(k)];
      for (int v : {n.inputs[0], n.inputs[1], n.output}) want.push_back(probe.add_node("Identity", {v}));
    }
    const std::vector<Array> at = evaluate_steps(probe, want, feeds);
    for (size_t p = 0; p < products.size(); p++) {
      const hir::Node& n = g.nodes()[static_cast<size_t>(products[p])];
      const std::vector<float> a = floats(at[3 * p]), b = floats(at[3 * p + 1]), now = floats(at[3 * p + 2]);
      const int64_t M = at[3 * p].shape[0], K = at[3 * p].shape[1], N = at[3 * p + 1].shape[1];
      std::vector<double> exact(static_cast<size_t>(M * N), 0.0);
      double top = 0;
      for (int64_t i = 0; i < M; i++)
        for (int64_t j = 0; j < N; j++) {
          double& s = exact[static_cast<size_t>(i * N + j)];
          for (int64_t k = 0; k < K; k++) s += static_cast<double>(a[static_cast<size_t>(i * K + k)]) * b[static_cast<size_t>(k * N + j)];
          top = std::max(top, std::fabs(s));
        }
      auto error = [&](const std::vector<float>& c) {
        double worst = 0;
        for (size_t i = 0; i < c.size(); i++) {
          const double e = std::fabs(c[i] - exact[i]);
          if (!(e <= worst)) worst = std::isnan(e) ? INFINITY : e;
        }
        return top > 0 ? worst / top : worst;
      };
      TensorCoreError r;
      r.value = g.value(n.output).name;
      r.float32 = error(now);
      for (const char* f : kFormats) r.format[f] = error(product(a, b, M, K, N, f));
      const char* small = r.format["bf16"] < r.format["f16"] ? "bf16" : "f16";
      for (const char* f : {small, "tf32", "tf32x2"}) if (r.chosen.empty() && r.format[f] <= tolerance) r.chosen = f;
      if (!r.chosen.empty()) chosen[n.output] = r.chosen;
      if (report) report->push_back(r);
    }
  }
  return g.with_nodes([&](const hir::Node& n) {
    hir::Node m = n;
    auto c = chosen.find(n.output);
    if (c == chosen.end()) return m;
    m.domain = "nfcxx";
    m.op = "TensorCoreMatMul";
    m.attrs = {hir::Attribute::String("format", c->second)};
    return m;
  });
}

}  // namespace nfcuop
