// nfcuop::hir::Lowerer: the ONNX operators of a hir::Graph as UOp tensors (nfcuop_ut.hpp). See nfcuop_hir.hpp.
#include "nfcuop_hir.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <set>
#include <vector>

namespace nfcuop {
namespace hir {

namespace {

// Operator notes. There is no gather, sliding-window or erf primitive in the UOp layer, so these are built from the movement
// and ALU ops that exist (cost in brackets; n = the number of output elements):
//   Gather     one-hot select: where(idx == j, data, -0.0) summed over the axis [n * S elements, S = the axis size]
//   Erf        Taylor series in float64 (no cancellation), see erf_tensor [about 4 * 64 nodes per Erf, float64 work]
//   Conv       one strided slice of the padded input per kernel position, one matmul per position [K matmuls, K = kernel size]
//   MaxPool    the same slices and K-1 Max nodes (a NaN in a window is ignored, as ut::maximum ignores a NaN operand: not checked
//              against onnxruntime); AveragePool the slices, a sum and a divide by a constant of the output shape
//   norms      mean and population variance (ut::Tensor::var), then the formula
//   quantization  QuantizeLinear: a divide, then a rounding to even and the saturation in integer operations (saturate_int8: no
//              libm, so Hexagon can run it) [about 20 nodes per element];
//              DequantizeLinear: casts, a subtract and a multiply; MatMulInteger: the int8 operands cast to int32 and the plain
//              matmul (the vrmpy form of scripts/uopgen), plus rank-1 corrections for nonzero zero points (int8_matmul);
//              QLinearMatMul: that, then onnxruntime's requantization in float32

constexpr int kErfTerms = 100;  // see erf_tensor

// Calls f for every index of `shape` in row-major order (a kernel, or the positions of an output).
template <class F>
void for_each_index(const Shape& shape, F f) {
  Shape at(shape.size(), 0);
  for (;;) {
    f(at);
    size_t k = shape.size();
    while (k > 0 && ++at[k - 1] == shape[k - 1]) at[--k] = 0;
    if (k == 0) return;
  }
}

Shape attr_axes(const Node& n, const char* name, size_t count, int64_t dflt) {
  Shape v = n.attr_ints(name);
  return v.empty() ? Shape(count, dflt) : v;
}

// Zero (or -inf, for MaxPool) padding of the spatial axes of an (N, C, D1, ...) tensor.
ut::Tensor pad_spatial(const ut::Tensor& x, const Shape& pb, const Shape& pe, bool neg_inf) {
  const size_t d = pb.size();
  if (std::all_of(pb.begin(), pb.end(), [](int64_t v) { return v == 0; }) && std::all_of(pe.begin(), pe.end(), [](int64_t v) { return v == 0; })) return x;
  Shape before(x.ndim(), 0), after(x.ndim(), 0);
  for (size_t k = 0; k < d; k++) { before[2 + k] = pb[k]; after[2 + k] = pe[k]; }
  if (neg_inf)
    return x.pad(before, after, x.dtype() == DType::Int8 ? Scalar::from_int(DType::Int8, -128) : Scalar::from_double(x.dtype(), -std::numeric_limits<double>::infinity()));
  return x.pad(before, after);
}

// The input elements that the outputs read at kernel position `kappa`: a strided slice per spatial axis of the padded input.
ut::Tensor window_slice(const ut::Tensor& xp, const Shape& kappa, const Shape& out, const Shape& strides, const Shape& dil) {
  ut::Tensor t = xp;
  for (size_t k = 0; k < out.size(); k++) {
    const int64_t start = kappa[k] * dil[k];
    t = t.slice(static_cast<int64_t>(2 + k), true, start, true, start + (out[k] - 1) * strides[k] + 1, strides[k]);
  }
  return t;
}

// AveragePool's divisors per output position: the kernel's size (count_include_pad=1) or the number of input elements under the
// window. Both are separable per spatial axis: the count of kernel positions whose input index lies inside the input.
Array average_divisors(const Shape& in, const Shape& out, const Shape& kernel, const Shape& strides, const Shape& dil, const Shape& pb, bool include_pad, DType dt) {
  const size_t d = out.size();
  std::vector<Shape> cnt(d);
  for (size_t k = 0; k < d; k++)
    for (int64_t o = 0; o < out[k]; o++) {
      int64_t c = 0;
      for (int64_t kk = 0; kk < kernel[k]; kk++) {
        const int64_t idx = o * strides[k] + kk * dil[k] - pb[k];
        if (include_pad || (idx >= 0 && idx < in[k])) c++;
      }
      cnt[k].push_back(c);
    }
  Array a(dt, out, {});
  for_each_index(out, [&](const Shape& at) {
    double v = 1;
    for (size_t k = 0; k < d; k++) v *= static_cast<double>(cnt[k][static_cast<size_t>(at[k])]);
    a.data.push_back(Scalar::from_double(dt, v));
  });
  return a;
}

// Gather along `axis` (non-negative) with int indices of any shape: out[.., i, ..] = data[.., idx[i], ..] (negative indices count from
// the end). Each output row picks its element with a one-hot mask: sum_j where(idx == j, data[.., j, ..], fill). The fill is -0.0 in
// float, so that the sum (which starts from the first element) gives exactly the selected value, -0.0 included. An index out of range
// selects nothing and gives -0.0 (or 0); constant indices are checked by shape inference, runtime indices are not.
ut::Tensor gather(ut::Session& s, const ut::Tensor& data, const ut::Tensor& idx, int64_t axis) {
  const Shape D = data.shape(), I = idx.shape();
  const int64_t S = D[static_cast<size_t>(axis)];
  const size_t P = static_cast<size_t>(axis), q = I.size(), Q = D.size() - P - 1;
  ut::Tensor ix = idx.astype(DType::Int64);
  ix = ut::where(ix < 0, ix + S, ix);
  Shape ishape(P, 1);
  ishape.insert(ishape.end(), I.begin(), I.end());
  ishape.push_back(1);
  ishape.insert(ishape.end(), Q, 1);
  Shape eshape(D.begin(), D.begin() + static_cast<std::ptrdiff_t>(P));
  eshape.insert(eshape.end(), I.begin(), I.end());
  eshape.push_back(S);
  eshape.insert(eshape.end(), D.begin() + static_cast<std::ptrdiff_t>(P) + 1, D.end());
  Shape rshape(D.begin(), D.begin() + static_cast<std::ptrdiff_t>(P));
  rshape.insert(rshape.end(), q, 1);
  rshape.insert(rshape.end(), D.begin() + static_cast<std::ptrdiff_t>(P), D.end());
  Shape arshape(P, 1);
  arshape.insert(arshape.end(), q, 1);
  arshape.push_back(S);
  arshape.insert(arshape.end(), Q, 1);
  ut::Tensor hit = ix.reshape(ishape) == s.arange(S, DType::Int64).reshape(arshape);
  const bool fl = is_float(data.dtype());
  ut::Tensor fill(&s, s.graph().constant(Scalar::from_double(data.dtype(), fl ? -0.0 : 0.0)));
  ut::Tensor sel = ut::where(hit, data.reshape(rshape), fill);
  return sel.sum(static_cast<int64_t>(P + q));
}

// erf(x) = 2/sqrt(pi) exp(-x^2) sum_{n>=0} x (2x^2)^n / (1*3*...*(2n+1)): every term is positive, so there is no cancellation. It is
// evaluated in float64 on x clamped to [-6, 6]: erf(6) = 1 - 2e-17 is 1 in float64 (and in float32), so the clamp is exact beyond it, and
// it keeps the terms from overflowing. NaN is restored at the end. Measured against std::erf on [-6, 6]: 2.3e-15 relative (|erf| >= 1e-3)
// with kErfTerms = 100 (tests/uop/test_nn.cpp checks it). The result is rounded to the input dtype once.
ut::Tensor erf_tensor(const ut::Tensor& x) {
  const DType dt = x.dtype();
  ut::Tensor xd = dt == DType::Float64 ? x : x.astype(DType::Float64);
  ut::Tensor c = xd.clip(-6.0, 6.0);
  ut::Tensor x2 = c * c * 2.0;
  ut::Tensor term = c, sum = c;
  for (int k = 0; k < kErfTerms; k++) {
    term = term * x2 * (1.0 / (2 * k + 3));   // t_{k+1} = t_k * 2x^2 / (2k+3)
    sum = sum + term;
  }
  ut::Tensor y = sum * (-(c * c)).exp() * 1.1283791670955126;   // 2/sqrt(pi)
  y = ut::where(xd != xd, xd, y);
  return dt == DType::Float64 ? y : y.astype(dt);
}

// Whether `id` is an initializer whose elements are all 0 (a zero point that changes nothing: it is left out of the lowering).
bool zero_initializer(const Graph& g, int id) {
  const Array* a = g.initializer(id);
  if (!a) return false;
  for (const Scalar& s : a->data)
    if (s.i != 0) return false;
  return true;
}

// A per-tensor quantization parameter as a scalar, a per-axis one (1-D) shaped to broadcast along `axis` of a rank-`rank` tensor.
ut::Tensor along_axis(const ut::Tensor& p, int64_t rank, int64_t axis) {
  if (p.size() == 1) return p.ndim() == 0 ? p : p.reshape({});
  Shape s(static_cast<size_t>(rank), 1);
  s[static_cast<size_t>(axis < 0 ? axis + rank : axis)] = p.shape()[0];
  return p.reshape(s);
}

// round(v) + zp saturated to [-128, 127], as int8 (QuantizeLinear's and QLinearMatMul's last step): v float32, zp int8 (shaped to
// broadcast) or none. The rounding is ties to even, as ONNX asks, built from integer operations rather than a Round node (which
// needs libm, and a freestanding Hexagon program has none): v is clamped to [-1024, 1024] (beyond it every result saturates; a NaN
// becomes -1024, so it gives -128 like onnxruntime, where ONNX leaves it undefined), truncated to int32 and corrected to the floor,
// and the fraction c - floor(c), exact in float32 for |c| <= 1024, decides: above 0.5 up, at 0.5 up when the floor is odd. Then zp
// is added and the sum clamped, all in int32.
ut::Tensor saturate_int8(const ut::Tensor& v, const ut::Tensor* zp) {
  const ut::Tensor c = v.clip(-1024.0, 1024.0);
  ut::Tensor t = c.astype(DType::Int32);           // toward zero
  t = ut::where(t.astype(DType::Float32) > c, t - 1, t);   // the floor
  const ut::Tensor frac = c - t.astype(DType::Float32);
  ut::Tensor r = ut::where((frac > 0.5) | ((frac == 0.5) & (t % 2 != 0)), t + 1, t);
  if (zp) r = r + zp->astype(DType::Int32);
  r = ut::minimum(ut::maximum(r, ut::detail::lift(r, -128, true)), ut::detail::lift(r, 127, true));
  return r.astype(DType::Int8);
}

// The int32 product of int8 A (.., M, K) and B (.., K, N) with zero points za ([], or [M, 1]) and zb ([], or [1, N]), int32 or
// none: (A - za) @ (B - zb) = A @ B - (rowsum A) zb - za (colsum B) + K za zb. A @ B is the plain matmul of the int8 operands
// cast to int32 (sum_k int32(a) * int32(b)), the form scripts/uopgen renders with HVX vrmpy (docs/notes/uop-kernel-script.md);
// the zero points only add rank-1 corrections. int32 wraps, so the identity holds bit for bit (modulo 2^32, like ONNX's
// accumulation in 32 bits).
ut::Tensor int8_matmul(const ut::Tensor& a, const ut::Tensor& b, const ut::Tensor* za, const ut::Tensor* zb) {
  const ut::Tensor A = a.astype(DType::Int32), B = b.astype(DType::Int32);
  ut::Tensor p = ut::matmul(A, B);
  if (zb) p = p - A.sum(ut::Axes{A.ndim() - 1}, true) * *zb;
  if (za) p = p - *za * B.sum(ut::Axes{B.ndim() - 2}, true);
  if (za && zb) p = p + *za * *zb * static_cast<int>(a.shape().back());
  return p;
}

// The sum of x (N, C, D1, ...) times w (M, C / group, K1, ...) under the node's window, `shape` (N, M, O1, ...), without a bias.
ut::Tensor convolve(const Node& n, const ut::Tensor& x, const ut::Tensor& w, const Shape& shape) {
  const size_t d = static_cast<size_t>(x.ndim()) - 2;
  const int64_t N = x.shape()[0], C = x.shape()[1], M = w.shape()[0], G = n.attr_int("group", 1);
  Shape kernel(w.shape().begin() + 2, w.shape().end());
  Shape strides = attr_axes(n, "strides", d, 1), dil = attr_axes(n, "dilations", d, 1), pads = attr_axes(n, "pads", 2 * d, 0);
  Shape pb(pads.begin(), pads.begin() + static_cast<std::ptrdiff_t>(d)), pe(pads.begin() + static_cast<std::ptrdiff_t>(d), pads.end());
  const Shape O(shape.begin() + 2, shape.end());
  const int64_t L = numel(O);
  ut::Tensor xp = pad_spatial(x, pb, pe, false);
  ut::Tensor acc;
  for_each_index(kernel, [&](const Shape& kap) {
    ut::Tensor p = window_slice(xp, kap, O, strides, dil).reshape({N, G, C / G, L});
    ut::Tensor wk = w;
    for (size_t k = 0; k < d; k++) wk = wk.slice(static_cast<int64_t>(2 + k), true, kap[k], true, kap[k] + 1, 1);
    ut::Tensor term = ut::matmul(wk.reshape({G, M / G, C / G}), p);   // (N, G, M/G, L)
    acc = acc.valid() ? acc + term : term;
  });
  return acc.reshape(shape);
}

}  // namespace

ut::Tensor Lowerer::get(int id) {
  auto it = memo_.find(id);
  if (it != memo_.end()) return it->second;
  // the values `id` needs that are not lowered yet: an explicit stack, then lowering in id order (producers have smaller ids)
  std::vector<int> need, stack{id};
  std::set<int> seen;
  while (!stack.empty()) {
    int v = stack.back();
    stack.pop_back();
    if (memo_.count(v) || !seen.insert(v).second) continue;
    need.push_back(v);
    if (g_.initializer(v) != nullptr || g_.producer(v) < 0) continue;
    if (as_inputs_.count(v) || !g_.nodes()[static_cast<size_t>(g_.producer(v))].domain.empty()) continue;
    for (int in : g_.nodes()[static_cast<size_t>(g_.producer(v))].inputs)
      if (in >= 0 && g_.initializer(in) == nullptr) stack.push_back(in);
  }
  std::sort(need.begin(), need.end());
  for (int v : need) lower_one(v);
  return memo_.at(id);
}

ut::Tensor Lowerer::lower_one(int id) {
  const Value& v = g_.value(id);
  if (!v.syms.empty()) {
    std::string syms;
    for (const std::string& x : v.syms) if (!x.empty()) syms += (syms.empty() ? "" : ", ") + x;
    throw Error("hir: lowering " + v.name + " needs its symbolic dimensions bound (" + syms + "): bind the graph first (Graph::bind, or hir::Evaluator)");
  }
  ut::Tensor out;
  if (const Array* a = g_.initializer(id)) {
    bool uniform = !a->data.empty();
    for (const Scalar& s : a->data) uniform = uniform && s == a->data[0];
    // a constant tensor with all elements equal is a Const (it folds); anything else is a buffer
    out = uniform ? ut::Tensor(&s_, s_.graph().constant(a->data[0], a->shape)) : s_.from(*a);
  } else if (g_.producer(id) < 0 || as_inputs_.count(id)) {
    out = s_.placeholder(v.name, v.shape, v.dtype);
  } else if (!g_.nodes()[static_cast<size_t>(g_.producer(id))].domain.empty()) {
    const Node& n = g_.nodes()[static_cast<size_t>(g_.producer(id))];
    throw Error("hir: " + n.domain + "::" + n.op + " is a custom operator, which has no lowering: run the graph in steps (evaluate_steps, CudaGraph)");
  } else {
    const Node& n = g_.nodes()[static_cast<size_t>(g_.producer(id))];
    const std::string& op = n.op;
    std::vector<ut::Tensor> in(n.inputs.size());
    for (size_t k = 0; k < n.inputs.size(); k++)
      if (n.inputs[k] >= 0 && g_.initializer(n.inputs[k]) == nullptr) in[k] = memo_.at(n.inputs[k]);
    // inputs that ONNX wants as constants are read, not lowered
    auto ints = [&](size_t k) { return g_.const_ints(n.inputs[k]); };
    auto has = [&](size_t k) { return k < n.inputs.size() && n.inputs[k] >= 0; };
    auto arg = [&](size_t k) { return in[k].valid() ? in[k] : get(n.inputs[k]); };   // an initializer used as data: lowered here
    if (op == "Identity") out = arg(0);
    else if (op == "Cast") out = arg(0).astype(v.dtype);
    else if (op == "Neg") out = -arg(0);
    else if (op == "Abs") out = arg(0).abs();
    else if (op == "Relu") out = arg(0).relu();
    else if (op == "Not") out = ut::logical_not(arg(0));
    else if (op == "Sqrt") out = arg(0).sqrt();
    else if (op == "Exp") out = arg(0).exp();
    else if (op == "Log") out = arg(0).log();
    else if (op == "Sin") out = arg(0).sin();
    else if (op == "Acos") out = arg(0).acos();
    else if (op == "Acosh") out = arg(0).acosh();
    else if (op == "Asin") out = arg(0).asin();
    else if (op == "Asinh") out = arg(0).asinh();
    else if (op == "Atan") out = arg(0).atan();
    else if (op == "Atanh") out = arg(0).atanh();
    else if (op == "Cosh") out = arg(0).cosh();
    else if (op == "Sinh") out = arg(0).sinh();
    else if (op == "Tan") out = arg(0).tan();
    else if (op == "Round") out = arg(0).round();
    else if (op == "Log2") out = arg(0).log2();
    else if (op == "Log10") out = arg(0).log10();
    else if (op == "Expm1") out = arg(0).expm1();
    else if (op == "Log1p") out = arg(0).log1p();
    else if (op == "Cos") out = arg(0).cos();
    else if (op == "Tanh") out = arg(0).tanh();
    else if (op == "Sigmoid") out = arg(0).sigmoid();
    else if (op == "Add") out = arg(0) + arg(1);
    else if (op == "Sub") out = arg(0) - arg(1);
    else if (op == "Mul") out = arg(0) * arg(1);
    else if (op == "Div") out = is_float(v.dtype) ? arg(0) / arg(1) : ut::trunc_divide(arg(0), arg(1));
    else if (op == "Mod") out = n.attr_int("fmod", 0) ? ut::c_remainder(arg(0), arg(1)) : ut::remainder(arg(0), arg(1));
    else if (op == "Max") out = ut::maximum(arg(0), arg(1));
    else if (op == "Min") out = ut::minimum(arg(0), arg(1));
    else if (op == "Atan2") out = ut::atan2(arg(0), arg(1));
    else if (op == "BitwiseLeftShift") out = ut::shift_left(arg(0), arg(1));
    else if (op == "BitwiseRightShift") out = ut::shift_right(arg(0), arg(1));
    else if (op == "And" || op == "BitwiseAnd") out = arg(0) & arg(1);
    else if (op == "Or" || op == "BitwiseOr") out = arg(0) | arg(1);
    else if (op == "Xor" || op == "BitwiseXor") out = arg(0) ^ arg(1);
    else if (op == "Equal") out = arg(0) == arg(1);
    else if (op == "Less") out = arg(0) < arg(1);
    else if (op == "Greater") out = arg(0) > arg(1);
    else if (op == "LessOrEqual") out = arg(0) <= arg(1);
    else if (op == "GreaterOrEqual") out = arg(0) >= arg(1);
    else if (op == "Where") out = ut::where(arg(0), arg(1), arg(2));
    else if (op == "Clip") {
      out = arg(0);
      if (has(1)) out = ut::maximum(out, arg(1));
      if (has(2)) out = ut::minimum(out, arg(2));
    }
    else if (op == "MatMul") out = ut::matmul(arg(0), arg(1));
    else if (op == "Transpose") out = n.has_attr("perm") ? arg(0).transpose(n.attr("perm")->ints) : arg(0).transpose();
    else if (op == "Reshape" || op == "Squeeze" || op == "Unsqueeze" || op == "Flatten") out = arg(0).reshape(v.shape);
    else if (op == "GlobalAveragePool") {
      Shape axes;
      for (size_t k = 2; k < v.shape.size(); k++) axes.push_back(static_cast<int64_t>(k));
      out = arg(0).mean(axes, true);
    }
    else if (op == "Expand") out = arg(0).broadcast_to(v.shape);
    else if (op == "ReduceSum" || op == "ReduceMean" || op == "ReduceMax" || op == "ReduceMin" || op == "ReduceProd") {
      ut::Axes axes = has(1) ? ints(1) : ut::Axes{};   // none: all of them
      bool keep = n.attr_int("keepdims", 1) != 0;
      ut::Tensor x = arg(0);
      out = op == "ReduceSum" ? x.sum(axes, keep) : op == "ReduceMean" ? x.mean(axes, keep) : op == "ReduceMax" ? x.max(axes, keep)
            : op == "ReduceMin" ? x.min(axes, keep) : x.prod(axes, keep);
    }
    else if (op == "Softmax") out = arg(0).softmax(n.attr_int("axis", -1));
    else if (op == "LogSoftmax") out = arg(0).log_softmax(n.attr_int("axis", -1));
    else if (op == "Slice") {
      std::vector<int64_t> starts = ints(1), ends = ints(2), axes, steps;
      if (has(3)) axes = ints(3); else for (size_t k = 0; k < starts.size(); k++) axes.push_back(static_cast<int64_t>(k));
      if (has(4)) steps = ints(4); else steps.assign(starts.size(), 1);
      out = arg(0);
      for (size_t k = 0; k < starts.size(); k++) out = out.slice(axes[k], true, starts[k], true, ends[k], steps[k]);
    }
    else if (op == "Pad") {
      std::vector<int64_t> pads = ints(1);
      const size_t r = pads.size() / 2;
      Shape before(pads.begin(), pads.begin() + static_cast<std::ptrdiff_t>(r)), after(pads.begin() + static_cast<std::ptrdiff_t>(r), pads.end());
      out = has(2) ? arg(0).pad(before, after, g_.initializer(n.inputs[2])->data[0]) : arg(0).pad(before, after);
    }
    else if (op == "Concat") {
      std::vector<ut::Tensor> parts;
      for (size_t k = 0; k < n.inputs.size(); k++) parts.push_back(arg(k));
      out = ut::concatenate(parts, n.attr_int("axis", 0));
    }
    else if (op == "Erf") out = erf_tensor(arg(0));
    else if (op == "ArgMax" || op == "ArgMin")
      out = (op == "ArgMax" ? ut::argmax : ut::argmin)(arg(0), n.attr_int("axis", 0), n.attr_int("keepdims", 1) != 0, n.attr_int("select_last_index", 0) != 0);
    else if (op == "Tile") {   // (d0, d1, ..) -> (1, d0, 1, d1, ..) -> (r0, d0, r1, d1, ..) by Expand -> (r0 d0, r1 d1, ..)
      ut::Tensor x = arg(0);
      const std::vector<int64_t> reps = ints(1);
      Shape inter, big;
      for (size_t k = 0; k < x.shape().size(); k++) {
        inter.insert(inter.end(), {1, x.shape()[k]});
        big.insert(big.end(), {reps[k], x.shape()[k]});
      }
      out = x.reshape(inter).broadcast_to(big).reshape(v.shape);
    }
    else if (op == "CumSum") out = arg(0).cumsum(ints(1).at(0), n.attr_int("exclusive", 0) != 0, n.attr_int("reverse", 0) != 0);
    else if (op == "Pow") out = ut::pow(arg(0), arg(1));
    else if (op == "Floor") out = arg(0).floor();
    else if (op == "Ceil") out = arg(0).ceil();
    else if (op == "IsNaN") out = arg(0).isnan();
    else if (op == "IsInf") {   // +inf and/or -inf, by the attributes (both by default); neither: all false
      const ut::Tensor x = arg(0);
      const bool pos = n.attr_int("detect_positive", 1) != 0, neg = n.attr_int("detect_negative", 1) != 0;
      ut::Tensor hit;
      if (pos) hit = x == std::numeric_limits<double>::infinity();
      if (neg) hit = hit.valid() ? hit | (x == -std::numeric_limits<double>::infinity()) : x == -std::numeric_limits<double>::infinity();
      out = hit.valid() ? hit : s_.full(v.shape, 0, DType::Bool);
    }
    else if (op == "Gather") {
      int64_t ax = n.attr_int("axis", 0);
      ut::Tensor data = arg(0);
      if (ax < 0) ax += data.ndim();
      // constant indices in steps (RoPE's rotate-half takes 0..63 and 64..127): a strided slice, reshaped to the indices'
      // shape. The one-hot sum selects one element per output, so the values are the same.
      bool range = false;
      if (const Array* c = g_.initializer(n.inputs[1]); c && !c->data.empty()) {
        const int64_t S = data.shape()[static_cast<size_t>(ax)], cnt = static_cast<int64_t>(c->data.size());
        auto at = [&](size_t k) { const int64_t i = c->data[k].i; return i < 0 ? i + S : i; };
        const int64_t start = at(0), step = cnt > 1 ? at(1) - start : 1;
        range = step >= 1 && start >= 0 && start + (cnt - 1) * step < S;
        for (size_t k = 0; range && k < c->data.size(); k++) range = at(k) == start + static_cast<int64_t>(k) * step;
        if (range) {
          ut::Tensor sl = data.slice(ax, true, start, true, start + (cnt - 1) * step + 1, step);
          Shape os(data.shape().begin(), data.shape().begin() + ax);
          os.insert(os.end(), c->shape.begin(), c->shape.end());
          os.insert(os.end(), data.shape().begin() + ax + 1, data.shape().end());
          out = sl.reshape(os);
        }
      }
      if (!range) out = gather(s_, data, arg(1), ax);
    }
    else if (op == "OneHot") {   // values[1] where the index (negative from the end) is the position along the new axis, else values[0]
      const int64_t depth = g_.const_ints(n.inputs[1]).at(0);
      ut::Tensor ix = arg(0).astype(DType::Int64);
      ix = ut::where(ix < 0, ix + depth, ix);
      const Shape I = ix.shape();
      int64_t ax = n.attr_int("axis", -1);
      if (ax < 0) ax += static_cast<int64_t>(I.size()) + 1;
      Shape ishape(I), ashape(I.size() + 1, 1), one(I.size() + 1, 1);
      ishape.insert(ishape.begin() + ax, 1);
      ashape[static_cast<size_t>(ax)] = depth;
      ut::Tensor hit = ix.reshape(ishape) == s_.arange(depth, DType::Int64).reshape(ashape);
      ut::Tensor v = arg(2).reshape({2});
      out = ut::where(hit, v.slice(0, true, 1, true, 2, 1).reshape(one), v.slice(0, true, 0, true, 1, 1).reshape(one));
    }
    else if (op == "Gemm") {
      ut::Tensor a = arg(0), b = arg(1);
      if (n.attr_int("transA", 0)) a = a.transpose();
      if (n.attr_int("transB", 0)) b = b.transpose();
      ut::Tensor y = ut::matmul(a, b);
      const double alpha = n.attr_float("alpha", 1.0), beta = n.attr_float("beta", 1.0);
      if (alpha != 1.0) y = y * alpha;
      if (has(2) && beta != 0.0) {   // beta = 0 ignores C (so a NaN in C does not reach the output)
        ut::Tensor c = arg(2);
        if (beta != 1.0) c = c * beta;
        y = y + c.broadcast_to(v.shape);
      }
      out = y;
    }
    else if (op == "Conv") {
      ut::Tensor y = convolve(n, arg(0), arg(1), v.shape);
      if (has(2)) {
        Shape bs(v.shape.size(), 1);
        bs[1] = v.shape[1];
        y = y + arg(2).reshape(bs);
      }
      out = y;
    }
    else if (op == "QLinearConv") {
      // the sum of (x - x_zero_point) * (w - w_zero_point) and B in int32, then onnxruntime's requantization (see QLinearMatMul). The padding
      // is after the zero point is taken off, so it is the real 0.
      const int64_t M = v.shape[1];
      auto per_kernel = [&](size_t k, const Shape& s) { const ut::Tensor p = arg(k); return p.size() == 1 ? p.reshape({}) : p.reshape(s); };
      Shape ws(v.shape.size(), 1), bs(v.shape.size(), 1);
      ws[0] = M;
      bs[1] = M;
      const ut::Tensor x = arg(0).astype(DType::Int32) - per_kernel(2, {}).astype(DType::Int32);
      const ut::Tensor w = arg(3).astype(DType::Int32) - per_kernel(5, ws).astype(DType::Int32);
      ut::Tensor acc = convolve(n, x, w, v.shape);
      if (has(8)) acc = acc + arg(8).reshape(bs);
      const ut::Tensor m = per_kernel(1, {}) * per_kernel(4, bs) / per_kernel(6, {});
      const ut::Tensor yz = per_kernel(7, {});
      out = saturate_int8(acc.astype(DType::Float32) * m, &yz);
    }
    else if (op == "QLinearAdd") {
      auto one = [&](size_t k) { return arg(k).reshape({}); };
      auto side = [&](size_t k) { return (arg(k).astype(DType::Int32) - one(k + 2).astype(DType::Int32)).astype(DType::Float32) * (one(k + 1) / one(6)); };
      const ut::Tensor yz = one(7);
      out = saturate_int8(side(0) + side(3), &yz);
    }
    else if (op == "QLinearAveragePool" || op == "QLinearGlobalAveragePool") {
      // the int32 sum of x - x_zero_point under the window, times x_scale / (y_scale * how many there are)
      auto one = [&](size_t k) { return arg(k).reshape({}); };
      const ut::Tensor x = arg(0).astype(DType::Int32) - one(2).astype(DType::Int32);
      const ut::Tensor yz = one(4);
      ut::Tensor sum, count;
      if (op == "QLinearGlobalAveragePool") {
        Shape axes;
        int64_t size = 1;
        for (int64_t k = 2; k < x.ndim(); k++) { axes.push_back(k); size *= x.shape()[static_cast<size_t>(k)]; }
        sum = x.sum(ut::Axes(axes.begin(), axes.end()), true);
        out = saturate_int8(sum.astype(DType::Float32) * (one(1) / (one(3) * static_cast<double>(size))), &yz);
      } else {
        const size_t d = static_cast<size_t>(x.ndim()) - 2;
        Shape kernel = attr_axes(n, "kernel_shape", d, 1), strides = attr_axes(n, "strides", d, 1), dil = attr_axes(n, "dilations", d, 1);
        Shape pads = attr_axes(n, "pads", 2 * d, 0);
        Shape pb(pads.begin(), pads.begin() + static_cast<std::ptrdiff_t>(d)), pe(pads.begin() + static_cast<std::ptrdiff_t>(d), pads.end());
        const Shape O(v.shape.begin() + 2, v.shape.end()), in(x.shape().begin() + 2, x.shape().end());
        ut::Tensor xp = pad_spatial(x, pb, pe, false);
        for_each_index(kernel, [&](const Shape& kap) {
          ut::Tensor t = window_slice(xp, kap, O, strides, dil);
          sum = !sum.valid() ? t : sum + t;
        });
        Shape ds(v.shape.size(), 1);
        std::copy(O.begin(), O.end(), ds.begin() + 2);
        count = s_.from(average_divisors(in, O, kernel, strides, dil, pb, n.attr_int("count_include_pad", 0) != 0, DType::Float32)).reshape(ds);
        out = saturate_int8(sum.astype(DType::Float32) * (one(1) / (one(3) * count)), &yz);
      }
    }
    else if (op == "QGemm") {
      // QLinearMatMul's product and requantization, with A and B transposed first as the attributes say and Bias (scaled by
      // a_scale * b_scale) added to the int32 sum
      ut::Tensor a = arg(0), b = arg(3);
      if (n.attr_int("transA", 0) != 0) a = a.transpose();
      if (n.attr_int("transB", 0) != 0) b = b.transpose();
      const ut::Tensor za = arg(2).reshape({}).astype(DType::Int32);
      const ut::Tensor zb = along_axis(arg(5), 2, 1).astype(DType::Int32);
      ut::Tensor acc = int8_matmul(a, b, &za, &zb);
      if (has(6)) acc = acc + arg(6);
      const ut::Tensor m = arg(1).reshape({}) * along_axis(arg(4), 2, 1) / arg(7).reshape({});
      const ut::Tensor yz = arg(8).reshape({});
      out = saturate_int8(acc.astype(DType::Float32) * m, &yz);
    }
    else if (op == "QLinearSoftmax") {
      auto one = [&](size_t k) { return arg(k).reshape({}); };
      const ut::Tensor x = (arg(0).astype(DType::Int32) - one(2).astype(DType::Int32)).astype(DType::Float32) * one(1);
      const ut::Tensor yz = one(4);
      out = saturate_int8(x.softmax(n.attr_int("axis", -1)) / one(3), &yz);
    }
    else if (op == "MaxPool" || op == "AveragePool") {
      ut::Tensor x = arg(0);
      const bool is_max = op == "MaxPool";
      const size_t d = static_cast<size_t>(x.ndim()) - 2;
      Shape kernel = attr_axes(n, "kernel_shape", d, 1), strides = attr_axes(n, "strides", d, 1), dil = attr_axes(n, "dilations", d, 1);
      Shape pads = attr_axes(n, "pads", 2 * d, 0);
      Shape pb(pads.begin(), pads.begin() + static_cast<std::ptrdiff_t>(d)), pe(pads.begin() + static_cast<std::ptrdiff_t>(d), pads.end());
      const Shape O(v.shape.begin() + 2, v.shape.end());
      ut::Tensor xp = pad_spatial(x, pb, pe, is_max);
      ut::Tensor acc;
      for_each_index(kernel, [&](const Shape& kap) {
        ut::Tensor t = window_slice(xp, kap, O, strides, dil);
        acc = !acc.valid() ? t : is_max ? ut::maximum(acc, t) : acc + t;
      });
      if (!is_max) {
        Shape in(x.shape().begin() + 2, x.shape().end());
        Array div = average_divisors(in, O, kernel, strides, dil, pb, n.attr_int("count_include_pad", 0) != 0, x.dtype());
        Shape ds(v.shape.size(), 1);
        std::copy(O.begin(), O.end(), ds.begin() + 2);
        acc = acc / s_.from(div).reshape(ds);
      }
      out = acc;
    }
    else if (op == "BatchNormalization") {   // inference: (x - mean) * scale / sqrt(var + eps) + B, per channel
      ut::Tensor x = arg(0);
      Shape ps(x.shape().size(), 1);
      ps[1] = x.shape()[1];
      auto P = [&](size_t k) { return arg(k).reshape(ps); };
      out = (x - P(3)) * P(1) / ut::sqrt(P(4) + n.attr_float("epsilon", 1e-5)) + P(2);
    }
    else if (op == "InstanceNormalization") {   // per (n, c), over the spatial axes
      ut::Tensor x = arg(0);
      ut::Axes sp;
      for (int64_t k = 2; k < x.ndim(); k++) sp.push_back(k);
      Shape ps(x.shape().size(), 1);
      ps[1] = x.shape()[1];
      ut::Tensor mu = x.mean(sp, true), var = x.var(sp, true);
      out = (x - mu) * arg(1).reshape(ps) / ut::sqrt(var + n.attr_float("epsilon", 1e-5)) + arg(2).reshape(ps);
    }
    else if (op == "LayerNormalization") {   // over the axes from `axis` on: (x - mean) / sqrt(var + eps) * Scale + B
      ut::Tensor x = arg(0);
      const int64_t r = x.ndim();
      int64_t axis = n.attr_int("axis", -1);
      if (axis < 0) axis += r;
      ut::Axes ax;
      Shape ps(static_cast<size_t>(r), 1);
      for (int64_t k = axis; k < r; k++) { ax.push_back(k); ps[static_cast<size_t>(k)] = x.shape()[static_cast<size_t>(k)]; }
      ut::Tensor mu = x.mean(ax, true), var = x.var(ax, true);
      ut::Tensor y = (x - mu) / ut::sqrt(var + n.attr_float("epsilon", 1e-5)) * arg(1).reshape(ps);
      if (has(2)) y = y + arg(2).reshape(ps);
      out = y;
    }
    else if (op == "QuantizeLinear" || op == "DequantizeLinear") {
      // see infer in nfcuop_hir.cpp for the ONNX semantics. Quantize: round(x / scale) + zp, saturated to int8 (saturate_int8).
      // Dequantize: (int32(x) - int32(zp)) converted to float32, times the scale (onnxruntime's order of operations).
      const ut::Tensor x = arg(0);
      const int64_t axis = n.attr_int("axis", 1);
      const ut::Tensor scale = along_axis(arg(1), x.ndim(), axis);
      ut::Tensor zp;
      if (has(2) && !zero_initializer(g_, n.inputs[2])) zp = along_axis(arg(2), x.ndim(), axis);
      if (op == "QuantizeLinear") out = saturate_int8(x / scale, zp.valid() ? &zp : nullptr);
      else {
        ut::Tensor xi = x.astype(DType::Int32);
        if (zp.valid()) xi = xi - zp.astype(DType::Int32);
        out = xi.astype(DType::Float32) * scale;
      }
    }
    else if (op == "MatMulInteger" || op == "QLinearMatMul") {
      // a zero point (int8 initializer of zeros: none), as int32 shaped [] (per tensor), [M, 1] (rows of A) or [1, N] (columns of B)
      const bool ql = op == "QLinearMatMul";
      const size_t ia = 0, ib = ql ? 3 : 1, iza = 2, izb = ql ? 5 : 3;
      auto zero_point = [&](size_t k, int64_t axis) {
        if (!has(k) || zero_initializer(g_, n.inputs[k])) return ut::Tensor();
        return along_axis(arg(k), 2, axis).astype(DType::Int32);
      };
      const ut::Tensor za = zero_point(iza, 0), zb = zero_point(izb, 1);
      ut::Tensor acc = int8_matmul(arg(ia), arg(ib), za.valid() ? &za : nullptr, zb.valid() ? &zb : nullptr);
      if (!ql) out = acc;
      else {
        // onnxruntime's requantization (MlasRequantizeOutput): float(acc) * (a_scale * b_scale / y_scale), all in float32
        const ut::Tensor m = along_axis(arg(1), 2, 0) * along_axis(arg(4), 2, 1) / along_axis(arg(6), 2, 0);
        const ut::Tensor yz = along_axis(arg(7), 2, 0);
        out = saturate_int8(acc.astype(DType::Float32) * m, zero_initializer(g_, n.inputs[7]) ? nullptr : &yz);
      }
    }
    else throw Error(op + ": no lowering");
  }
  if (out.shape() != v.shape || out.dtype() != v.dtype)
    throw Error("lowering of " + v.name + " gave " + name(out.dtype()) + to_string(out.shape()) + ", expected " + name(v.dtype) + to_string(v.shape));
  memo_[id] = out;
  return out;
}

std::vector<Array> Evaluator::eval(const Bindings& b, const std::vector<int>& outputs, const std::map<std::string, Array>& feeds) {
  std::string key;  // the bindings in name order, each name length-prefixed so that no two keys are alike
  for (const auto& kv : b) key += std::to_string(kv.first.size()) + ":" + kv.first + "=" + std::to_string(kv.second) + ";";
  auto it = cache_.find(key);
  if (it == cache_.end()) it = cache_.emplace(key, std::unique_ptr<Entry>(new Entry(g_.bind(b)))).first;
  Entry& e = *it->second;
  for (int in : e.bound.inputs()) {
    const Value& v = e.bound.value(in);
    auto f = feeds.find(v.name);
    if (f != feeds.end() && (f->second.shape != v.shape || f->second.dtype != v.dtype))
      throw Error("hir: the feed for " + v.name + " is " + name(f->second.dtype) + to_string(f->second.shape) + ", the bound graph needs " + name(v.dtype) + to_string(v.shape));
  }
  std::vector<ut::Tensor> ts;
  for (int o : outputs) ts.push_back(e.low.get(o));
  return e.s.eval_all(ts, feeds);
}

}  // namespace hir
}  // namespace nfcuop
