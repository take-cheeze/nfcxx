// nfcuop::hir: the ONNX-style graph, shape inference and the ONNX exporter. See nfcuop_hir.hpp.
#include "nfcuop_hir.hpp"
#include "nfcuop_shaping.hpp"

#include <algorithm>
#include <cstring>
#include <set>

namespace nfcuop {
namespace hir {

using onnxsim::SymExpr;
namespace shaping = onnxsim::shaping;

const Attribute* Node::attr(const std::string& n) const {
  for (const Attribute& a : attrs) if (a.name == n) return &a;
  return nullptr;
}
int64_t Node::attr_int(const std::string& n, int64_t dflt) const {
  const Attribute* a = attr(n);
  return a ? a->i : dflt;
}
double Node::attr_float(const std::string& n, double dflt) const {
  const Attribute* a = attr(n);
  return a ? a->f : static_cast<float>(dflt);
}
std::vector<int64_t> Node::attr_ints(const std::string& n) const {
  const Attribute* a = attr(n);
  return a ? a->ints : std::vector<int64_t>{};
}

int onnx_dtype(DType d) {
  switch (d) {
    case DType::Float32: return 1;
    case DType::Int32: return 6;
    case DType::Int64: return 7;
    case DType::Bool: return 9;
    case DType::Float64: return 11;
    case DType::Int8: return 3;
  }
  return 0;
}
static bool dtype_from_onnx(int64_t t, DType& d) {
  switch (t) {
    case 1: d = DType::Float32; return true;
    case 6: d = DType::Int32; return true;
    case 7: d = DType::Int64; return true;
    case 9: d = DType::Bool; return true;
    case 11: d = DType::Float64; return true;
    case 3: d = DType::Int8; return true;
  }
  return false;
}

// ---- the graph ----

namespace {

// The dimensions of a value and a value of given dimensions.
Dims dims_of(const Value& v) {
  if (!v.exprs.empty()) return v.exprs;
  Dims out;
  for (int64_t s : v.shape) out.push_back(Dim(s));
  return out;
}

// The symbol of a dimension that is exactly one symbol ("N"), "" for an integer or a polynomial ("4*N").
std::string pure_symbol(const Dim& d) {
  const auto& t = d.expr.terms();
  if (t.size() != 1 || t.begin()->second != 1 || t.begin()->first.size() != 1) return "";
  return t.begin()->first[0];
}

Value make_value(const std::string& name, DType d, const Dims& dims) {
  Value v{name, d, Shape(dims.size(), 0), {}, {}};
  bool symbolic = false;
  for (size_t k = 0; k < dims.size(); k++) {
    if (dims[k].is_symbol()) symbolic = true;
    else v.shape[k] = dims[k].size();
  }
  if (symbolic)
    for (const Dim& x : dims) {
      v.syms.push_back(pure_symbol(x));
      v.exprs.push_back(x);
    }
  return v;
}

}  // namespace

int64_t Dim::size() const {
  if (is_symbol()) throw Error("hir: the symbolic dimension " + str() + " has no size (bind the graph first)");
  return expr.to_int();
}

std::string to_string(const Dims& d) {
  std::string out = "[";
  for (size_t k = 0; k < d.size(); k++) out += (k ? "," : "") + d[k].str();
  return out + "]";
}

int Graph::new_value(const std::string& name_in, DType d, const Dims& shape) {
  int id = static_cast<int>(values_.size());
  std::string name = name_in.empty() ? "v" + std::to_string(id) : name_in;
  if (name_in.empty()) while (names_.count(name)) name += "_";  // an automatic name never collides with a user's
  else if (names_.count(name)) throw Error("hir: duplicate value name " + name);
  names_[name] = id;
  values_.push_back(make_value(name, d, shape));
  producer_.push_back(-1);
  return id;
}

int Graph::add_symbolic_input(const std::string& name, DType d, const Dims& shape) {
  if (name.empty()) throw Error("hir: an input needs a name");
  for (const Dim& k : shape) {
    if (!k.is_symbol() && k.size() < 1) throw Error("hir: input " + name + " has a dimension below 1");
    if (k.is_symbol() && pure_symbol(k).empty())
      throw Error("hir: input " + name + " has the dimension " + k.str() + "; an input's dimension is an integer or a symbol");
  }
  int id = new_value(name, d, shape);
  inputs_.push_back(id);
  return id;
}

int Graph::add_initializer(const std::string& name, const Array& a) {
  if (static_cast<int64_t>(a.data.size()) != numel(a.shape)) throw Error("hir: initializer data does not match its shape");
  int id = new_value(name, a.dtype, to_dims(a.shape));
  inits_[id] = a;
  return id;
}

const Value& Graph::value(int id) const {
  if (id < 0 || id >= static_cast<int>(values_.size())) throw Error("hir: no value " + std::to_string(id));
  return values_[id];
}
Dims Graph::dims(int id) const { return dims_of(value(id)); }
const Array* Graph::initializer(int id) const {
  auto it = inits_.find(id);
  return it == inits_.end() ? nullptr : &it->second;
}
int Graph::find_value(const std::string& n) const {
  auto it = names_.find(n);
  return it == names_.end() ? -1 : it->second;
}
int Graph::producer(int id) const { return producer_.at(static_cast<size_t>(id)); }

std::vector<std::string> Graph::symbols() const {
  std::set<std::string> s;
  for (int in : inputs_)
    for (const std::string& x : values_[in].syms)
      if (!x.empty()) s.insert(x);
  return std::vector<std::string>(s.begin(), s.end());
}

Graph Graph::bind(const Bindings& b) const {
  const std::vector<std::string> syms = symbols();
  for (const auto& kv : b) {
    if (std::find(syms.begin(), syms.end(), kv.first) == syms.end()) throw Error("hir: bind: the graph has no symbol " + kv.first);
    if (kv.second < 1) throw Error("hir: bind: the size of " + kv.first + " is " + std::to_string(kv.second) + ", below 1");
  }
  for (const std::string& s : syms)
    if (!b.count(s)) throw Error("hir: bind: the symbol " + s + " has no binding");
  return rebuilt(&b, nullptr);
}

Graph Graph::with_nodes(const std::function<Node(const Node&)>& f) const { return rebuilt(nullptr, &f); }

Graph Graph::rebuilt(const Bindings* b, const std::function<Node(const Node&)>* f) const {
  // Values are created in id order, so each gets the id it has here; a node is added when its output is reached.
  Graph g;
  for (size_t id = 0; id < values_.size(); id++) {
    const Value& v = values_[id];
    int nid;
    if (producer_[id] >= 0) {
      const Node& old = nodes_[static_cast<size_t>(producer_[id])];
      if (static_cast<int>(id) != old.output) continue;   // added with the node's first output
      const Node n = f ? (*f)(old) : old;
      if (!n.domain.empty()) {
        std::vector<std::string> names;
        for (int o : old.outputs) names.push_back(values_[static_cast<size_t>(o)].name);
        nid = g.add_custom_node(n.domain, n.op, n.inputs, n.attrs, names, n.name)[0];
      } else nid = g.add_node_named(n.op, n.inputs, n.attrs, v.name, n.name);
    } else if (const Array* a = initializer(static_cast<int>(id))) {
      nid = g.add_initializer(v.name, *a);
    } else {
      Dims d = dims_of(v);
      for (Dim& x : d)
        if (b && x.is_symbol()) x = Dim(b->at(pure_symbol(x)));   // an input's dimension is a symbol (add_symbolic_input)
      nid = g.add_symbolic_input(v.name, v.dtype, d);
    }
    if (nid != static_cast<int>(id) || (producer_[id] >= 0 && g.nodes_.back().outputs.size() != nodes_[static_cast<size_t>(producer_[id])].outputs.size()))
      throw Error("hir: copying the graph: value " + v.name + " got another id, or its node another number of outputs");
  }
  return g;
}

std::vector<int64_t> Graph::const_ints(int id) const {
  const Array* a = initializer(id);
  if (!a || !(a->dtype == DType::Int64 || a->dtype == DType::Int32)) throw Error("hir: " + value(id).name + " must be an int32 or int64 initializer");
  std::vector<int64_t> out;
  for (const Scalar& s : a->data) out.push_back(s.i);
  return out;
}

// ---- shape inference ----

namespace {

bool is_one(const Dim& d) { return !d.is_symbol() && d.size() == 1; }

// The shape rules of onnxsim (nfcuop_shaping.hpp) compute the shapes below; a dimension they could only name with a fresh symbol
// (unk_N, one of none of the inputs) is refused here, as hir has always refused what it cannot shape.
shaping::Shape to_shape(const Dims& d) {
  shaping::Shape s;
  for (const Dim& x : d) s.push_back(x.expr);
  return s;
}

Dims from_shape(const shaping::Shape& s) {
  Dims d;
  for (const SymExpr& e : s) d.push_back(Dim(e));
  return d;
}

bool is_fresh(const SymExpr& e, const Dims& inputs) {
  const std::string text = e.str();
  if (text.rfind("unk_", 0) != 0) return false;
  for (const Dim& d : inputs)
    if (d.str() == text) return false;
  return true;
}

// Numpy broadcasting of two shapes: 1 broadcasts to anything, a symbolic dimension to an equal one or to 1 (an ONNX rule: the
// dimension must be 1 at evaluation when it is not the same, so it is refused). The validation is here; the shape is onnxsim's.
Dims bcast2(const std::string& op, const Dims& a, const Dims& b) {
  size_t n = std::max(a.size(), b.size());
  for (size_t k = 0; k < n; k++) {
    Dim da = k < n - a.size() ? Dim(1) : a[k - (n - a.size())];
    Dim db = k < n - b.size() ? Dim(1) : b[k - (n - b.size())];
    if (da != db && !is_one(da) && !is_one(db)) throw Error(op + ": shapes " + to_string(a) + " and " + to_string(b) + " cannot be broadcast together");
  }
  shaping::FreshDims fresh;
  return from_shape(shaping::Broadcast({to_shape(a), to_shape(b)}, fresh));
}

int64_t norm(const std::string& op, int64_t axis, int64_t rank) {
  if (axis < -rank || axis >= rank) throw Error(op + ": axis " + std::to_string(axis) + " is out of range for rank " + std::to_string(rank));
  return axis < 0 ? axis + rank : axis;
}

// The sizes of dims[from..] for an operator that computes with them (a window, a channel count): a symbol there is an Error.
Shape static_sizes(const std::string& op, const Dims& d, size_t from, const std::string& what) {
  Shape s;
  for (size_t k = from; k < d.size(); k++) {
    if (d[k].is_symbol()) throw Error(op + ": " + what + " has the symbolic dimension " + d[k].str() + " at axis " + std::to_string(k) + "; only the batch axis (0) may be symbolic here");
    s.push_back(d[k].size());
  }
  return s;
}

// The spatial attributes of Conv and the pooling operators (ONNX): one value per spatial axis for strides and dilations
// (default 1), and pads as ONNX lists them (the begin of every axis, then the ends; default 0). auto_pad must be NOTSET:
// SAME_UPPER, SAME_LOWER and VALID are refused rather than guessed.
std::vector<int64_t> per_axis(const Node& n, const std::string& attr, size_t count, int64_t dflt, bool positive) {
  std::vector<int64_t> v = n.attr_ints(attr);
  if (v.empty()) return std::vector<int64_t>(count, dflt);
  if (v.size() != count) throw Error(n.op + ": " + attr + " has " + std::to_string(v.size()) + " entries, expected " + std::to_string(count));
  for (int64_t x : v)
    if (positive ? x < 1 : x < 0) throw Error(n.op + ": " + attr + " has the entry " + std::to_string(x) + ", which is out of range");
  return v;
}

struct Window {
  Shape strides, dilations, pads_begin, pads_end;
  Shape out;  // the spatial output shape
};

// Output sizes per ONNX: floor((in + pad_begin + pad_end - dilation*(kernel-1) - 1) / stride) + 1. ceil_mode=1 is accepted only
// where it gives the same size (ONNX's ceil formula, including its last-window correction); otherwise it is refused.
Window window(const Node& n, const Shape& in, const Shape& kernel, bool ceil_mode) {
  if (n.has_attr("auto_pad") && n.attr("auto_pad")->s != "NOTSET")
    throw Error(n.op + ": auto_pad " + n.attr("auto_pad")->s + " is not supported (give pads)");
  const size_t d = in.size();
  Window w;
  w.strides = per_axis(n, "strides", d, 1, true);
  w.dilations = per_axis(n, "dilations", d, 1, true);
  Shape pads = per_axis(n, "pads", 2 * d, 0, false);
  w.pads_begin.assign(pads.begin(), pads.begin() + static_cast<std::ptrdiff_t>(d));
  w.pads_end.assign(pads.begin() + static_cast<std::ptrdiff_t>(d), pads.end());
  for (size_t k = 0; k < d; k++) {
    const int64_t extent = w.dilations[k] * (kernel[k] - 1) + 1;
    const int64_t span = in[k] + w.pads_begin[k] + w.pads_end[k] - extent;
    if (span < 0) throw Error(n.op + ": the kernel (extent " + std::to_string(extent) + ") does not fit in axis " + std::to_string(k) + " of size " + std::to_string(in[k]) + " with its pads");
    const int64_t floor_out = span / w.strides[k] + 1;
    if (ceil_mode) {
      int64_t ceil_out = (span + w.strides[k] - 1) / w.strides[k] + 1;
      if ((ceil_out - 1) * w.strides[k] >= in[k] + w.pads_begin[k]) ceil_out--;
      if (ceil_out != floor_out) throw Error(n.op + ": ceil_mode=1 changes the output size of axis " + std::to_string(k) + "; only ceil_mode=0 is supported");
    }
    w.out.push_back(floor_out);
  }
  return w;
}

// Gemm's C input: unidirectional broadcasting to `out` (C is at most 2-D and each of its dimensions is 1 or the same)
bool broadcasts_to(const Dims& c, const Dims& out) {
  if (c.size() > out.size()) return false;
  for (size_t k = 0; k < c.size(); k++) {
    const Dim& dc = c[c.size() - 1 - k];
    const Dim& dout = out[out.size() - 1 - k];
    if (!is_one(dc) && dc != dout) return false;
  }
  return true;
}

// ---- quantization (ONNX QuantizeLinear-13, DequantizeLinear-13, MatMulInteger-10, QLinearMatMul-10: the versions in force at
// opset 18, which to_onnx writes) ----
//
// There is no uint8 dtype in nfcuop, so uint8 quantization (QuantizeLinear's default output type, MatMulInteger's and
// QLinearMatMul's uint8 operands) is refused; the ONNX reader names UINT8 when a model has such a tensor.

// Whether `id` is an initializer whose elements are all 0 (a zero point that changes nothing).
bool zero_initializer(const Graph& g, int id) {
  const Array* a = g.initializer(id);
  if (!a) return false;
  for (const Scalar& s : a->data)
    if (s.i != 0) return false;
  return true;
}

// The scale or zero point `p` of a QuantizeLinear / DequantizeLinear on x of dims `xd`: a scalar or a 1-element 1-D tensor
// (per tensor; onnxruntime takes the 1-element form as per tensor too), or a 1-D tensor of the size of x's dimension `axis`
// (per axis; `axis` defaults to 1 and may be negative). Returns whether it is per axis.
// A scale or zero point of the whole tensor, written as a scalar or as one element in one dimension.
bool one_element(const Dims& d) { return d.empty() || (d.size() == 1 && d[0] == Dim(1)); }

bool quant_param_shape(const std::string& op, const char* what, const Dims& p, const Dims& xd, int64_t axis_attr) {
  if (p.empty() || (p.size() == 1 && p[0] == Dim(1))) return false;
  if (p.size() != 1) throw Error(op + ": " + what + " must be a scalar (per tensor) or 1-D (per axis), got " + to_string(p));
  const int64_t ax = norm(op, axis_attr, static_cast<int64_t>(xd.size()));
  if (p[0] != xd[static_cast<size_t>(ax)]) throw Error(op + ": " + what + " " + to_string(p) + " does not match the size " + xd[static_cast<size_t>(ax)].str() + " of axis " + std::to_string(ax) + " of the input " + to_string(xd));
  return true;
}

// The shape of a MatMul of `a` and `b` (numpy's rules: batch dimensions broadcast; a 1-D operand is a row or a column).
Dims matmul_dims(const std::string& op, const Dims& da, const Dims& db) {
  if (da.empty() || db.empty()) throw Error(op + ": operands must be at least 1-D");
  const bool a1 = da.size() == 1, b1 = db.size() == 1;
  Dims sa = a1 ? Dims{Dim(1), da[0]} : da, sb = b1 ? Dims{db[0], Dim(1)} : db;
  if (sa.back() != sb[sb.size() - 2]) throw Error(op + ": shapes " + to_string(da) + " and " + to_string(db) + " do not align");
  Dims out = bcast2(op, Dims(sa.begin(), sa.end() - 2), Dims(sb.begin(), sb.end() - 2));
  if (!a1) out.push_back(sa[sa.size() - 2]);
  if (!b1) out.push_back(sb.back());
  return out;
}

Value infer(const Graph& g, const Node& n) {
  const std::string& op = n.op;
  auto fail = [&](const std::string& why) -> Value { throw Error(op + ": " + why); };
  auto V = [&](size_t k) -> const Value& {
    if (k >= n.inputs.size() || n.inputs[k] < 0) throw Error(op + ": missing input " + std::to_string(k));
    return g.value(n.inputs[k]);
  };
  auto D = [&](size_t k) -> Dims { return dims_of(V(k)); };
  auto present = [&](size_t k) { return k < n.inputs.size() && n.inputs[k] >= 0; };
  auto want_inputs = [&](size_t lo, size_t hi) {
    if (n.inputs.size() < lo || n.inputs.size() > hi) throw Error(op + ": expects " + std::to_string(lo) + (hi != lo ? ".." + std::to_string(hi) : "") + " inputs, got " + std::to_string(n.inputs.size()));
  };
  auto same_dtype = [&](const Value& a, const Value& b) {
    if (a.dtype != b.dtype) throw Error(op + ": input dtypes differ, " + name(a.dtype) + " and " + name(b.dtype) + " (ONNX has no implicit conversion)");
  };
  auto consts = [&](size_t k) { return g.const_ints(n.inputs[k]); };

  static const std::set<std::string> float_unary = {"Sqrt", "Exp", "Log", "Sin", "Cos", "Tanh", "Sigmoid", "Erf", "Floor", "Ceil",
                                                    "Acos", "Acosh", "Asin", "Asinh", "Atan", "Atanh", "Cosh", "Sinh", "Tan", "Round",
                                                    "Log2", "Log10", "Expm1", "Log1p"};
  static const std::set<std::string> arith = {"Add", "Sub", "Mul", "Div", "Max", "Min"};
  static const std::set<std::string> logical = {"And", "Or", "Xor"};
  static const std::set<std::string> bitwise = {"BitwiseAnd", "BitwiseOr", "BitwiseXor"};
  static const std::set<std::string> compare = {"Less", "Greater", "LessOrEqual", "GreaterOrEqual"};
  static const std::set<std::string> reduces = {"ReduceSum", "ReduceMean", "ReduceMax", "ReduceMin", "ReduceProd"};

  if (op == "Identity") { want_inputs(1, 1); return make_value("", V(0).dtype, D(0)); }
  if (op == "Neg" || op == "Abs" || op == "Relu") {
    want_inputs(1, 1);
    if (V(0).dtype == DType::Bool) fail("not defined for bool");
    return make_value("", V(0).dtype, D(0));
  }
  if (float_unary.count(op)) {
    want_inputs(1, 1);
    if (!is_float(V(0).dtype)) fail("float input needed, got " + std::string(name(V(0).dtype)));
    return make_value("", V(0).dtype, D(0));
  }
  if (op == "IsNaN" || op == "IsInf") {
    want_inputs(1, 1);
    if (!is_float(V(0).dtype)) fail("float input needed, got " + std::string(name(V(0).dtype)));
    return make_value("", DType::Bool, D(0));
  }
  if (op == "ArgMax" || op == "ArgMin") {   // int64 indices; axis (default 0), keepdims (1), select_last_index (0)
    want_inputs(1, 1);
    const Value& x = V(0);
    if (x.dtype == DType::Bool) fail("not defined for bool");
    const int64_t ax = norm(op, n.attr_int("axis", 0), static_cast<int64_t>(x.shape.size()));
    for (const char* a : {"keepdims", "select_last_index"}) {
      const int64_t f = n.attr_int(a, a[0] == 'k' ? 1 : 0);
      if (f != 0 && f != 1) fail(std::string(a) + " must be 0 or 1");
    }
    const bool keep = n.attr_int("keepdims", 1) != 0;
    Shape out;
    for (size_t k = 0; k < x.shape.size(); k++) {
      if (static_cast<int64_t>(k) != ax) out.push_back(x.shape[k]);
      else if (keep) out.push_back(1);
    }
    return Value{"", DType::Int64, out};
  }
  if (op == "Tile") {   // repeats: a constant, one entry per dimension, each at least 1 (ONNX allows 0, which gives an empty tensor)
    want_inputs(2, 2);
    const Shape& d = V(0).shape;
    std::vector<int64_t> reps = consts(1);
    if (reps.size() != d.size()) fail("repeats has " + std::to_string(reps.size()) + " entries for rank " + std::to_string(d.size()));
    Shape out = d;
    for (size_t k = 0; k < d.size(); k++) {
      if (reps[k] < 1) fail("repeats must be at least 1, got " + std::to_string(reps[k]));
      out[k] = d[k] * reps[k];
    }
    return Value{"", V(0).dtype, out};
  }
  if (op == "CumSum") {   // the axis is a constant: a scalar (or one element) of int32 or int64
    want_inputs(2, 2);
    const Value& x = V(0);
    if (x.dtype == DType::Bool) fail("not defined for bool");
    if (V(1).dtype != DType::Int32 && V(1).dtype != DType::Int64) fail("axis must be int32 or int64");
    if (numel(V(1).shape) != 1 || V(1).shape.size() > 1) fail("axis must be a scalar");
    norm(op, consts(1).at(0), static_cast<int64_t>(x.shape.size()));   // out of range is an error
    for (const char* a : {"exclusive", "reverse"}) {
      const int64_t f = n.attr_int(a, 0);
      if (f != 0 && f != 1) fail(std::string(a) + " must be 0 or 1");
    }
    return make_value("", x.dtype, D(0));
  }
  if (op == "Pow") {
    want_inputs(2, 2);
    same_dtype(V(0), V(1));   // ONNX allows another type for the exponent; hir does not convert, so the operands must agree
    if (V(0).dtype == DType::Bool) fail("not defined for bool");
    return make_value("", V(0).dtype, bcast2(op, D(0), D(1)));
  }
  if (op == "Not") {
    want_inputs(1, 1);
    if (V(0).dtype != DType::Bool) fail("bool input needed");
    return make_value("", DType::Bool, D(0));
  }
  if (op == "Cast") {
    want_inputs(1, 1);
    DType to;
    if (!n.has_attr("to") || !dtype_from_onnx(n.attr_int("to", 0), to)) fail("attribute `to` must be FLOAT(1), INT8(3), INT32(6), INT64(7), BOOL(9) or DOUBLE(11)");
    return make_value("", to, D(0));
  }
  if (op == "Atan2" || op == "BitwiseLeftShift" || op == "BitwiseRightShift") {   // not ONNX (is_onnx_operator): floats, and integers for the shifts
    want_inputs(2, 2);
    same_dtype(V(0), V(1));
    const DType d = V(0).dtype;
    if (op == "Atan2" && !is_float(d)) fail("float inputs needed, got " + std::string(name(d)));
    if (op != "Atan2" && !is_int(d)) fail("integer inputs needed, got " + std::string(name(d)));
    return make_value("", d, bcast2(op, D(0), D(1)));
  }
  if (arith.count(op) || op == "Mod" || logical.count(op) || bitwise.count(op) || op == "Equal" || compare.count(op)) {
    want_inputs(2, 2);
    const Value &a = V(0), &b = V(1);
    same_dtype(a, b);
    DType out = a.dtype;
    if (arith.count(op) || compare.count(op)) { if (a.dtype == DType::Bool) fail("not defined for bool"); }
    if (op == "Mod") {
      if (!is_int(a.dtype)) fail("integers only (floats would need fmod=1 and are not supported)");
      int64_t f = n.attr_int("fmod", 0);
      if (f != 0 && f != 1) fail("fmod must be 0 or 1");
    }
    if (logical.count(op) && a.dtype != DType::Bool) fail("bool inputs needed (use the Bitwise operators for integers)");
    if (bitwise.count(op) && !is_int(a.dtype)) fail("integer inputs needed");
    if (op == "Equal" || compare.count(op)) out = DType::Bool;
    return make_value("", out, bcast2(op, D(0), D(1)));
  }
  if (op == "Where") {
    want_inputs(3, 3);
    if (V(0).dtype != DType::Bool) fail("the condition must be bool");
    same_dtype(V(1), V(2));
    return make_value("", V(1).dtype, bcast2(op, bcast2(op, D(0), D(1)), D(2)));
  }
  if (op == "Clip") {
    want_inputs(1, 3);
    for (size_t k = 1; k < 3; k++)
      if (present(k)) {
        same_dtype(V(0), V(k));
        // a scalar by the standard; onnxruntime's quantizer and onnxsim also write one element in one dimension, which broadcasts to the same
        if (!V(k).shape.empty() && !(V(k).shape == Shape{1} && !V(0).shape.empty())) fail("min and max must be scalars");
      }
    if (V(0).dtype == DType::Bool) fail("not defined for bool");
    return make_value("", V(0).dtype, D(0));
  }
  if (op == "MatMul") {
    want_inputs(2, 2);
    const Value &a = V(0), &b = V(1);
    same_dtype(a, b);
    if (a.dtype == DType::Bool) fail("not defined for bool");
    return make_value("", a.dtype, matmul_dims(op, D(0), D(1)));
  }
  if (op == "Transpose") {
    want_inputs(1, 1);
    const Dims s = D(0);
    std::vector<int64_t> perm;
    if (const Attribute* p = n.attr("perm")) perm = p->ints;
    else for (size_t k = s.size(); k-- > 0;) perm.push_back(static_cast<int64_t>(k));
    std::vector<bool> seen(s.size(), false);
    if (perm.size() != s.size()) fail("perm " + to_string(perm) + " does not match rank " + std::to_string(s.size()));
    for (int64_t p : perm) {
      if (p < 0 || p >= static_cast<int64_t>(s.size()) || seen[p]) fail("perm " + to_string(perm) + " is not a permutation");
      seen[p] = true;
    }
    const std::optional<shaping::Shape> out = shaping::Transpose(to_shape(s), perm);
    if (!out) fail("perm " + to_string(perm) + " does not match rank " + std::to_string(s.size()));
    return make_value("", V(0).dtype, from_shape(*out));
  }
  if (op == "Reshape") {
    // The target holds integers, 0 (copy the input's dimension at that position) and at most one -1 (the rest). Sizes are exact
    // polynomials: without a -1 the products must be equal (4*N is 2*N*2); with one, the -1 is the input's size divided by the
    // product of the other dimensions, which must divide exactly (N*4 / 4 is N, N*4 / 3 is refused: 4N is not a multiple of 3).
    want_inputs(2, 2);
    const std::vector<int64_t> target = consts(1);
    const Dims in = D(0);
    const bool allowzero = n.attr_int("allowzero", 0) != 0;
    Dims out(target.size());
    int64_t unknown = -1;
    Dim known(1), total(1);
    for (const Dim& d : in) total = total * d;
    for (size_t k = 0; k < target.size(); k++) {
      if (target[k] == -1) {
        if (unknown >= 0) fail("only one dimension may be -1");
        unknown = static_cast<int64_t>(k);
        continue;
      }
      if (target[k] == 0 && !allowzero) {
        if (k >= in.size()) fail("a 0 in the shape copies a dimension the input does not have");
        out[k] = in[k];
      } else if (target[k] < 1) {
        fail("bad dimension in shape " + to_string(target));
      } else {
        out[k] = Dim(target[k]);
      }
      known = known * out[k];
    }
    if (unknown < 0) {
      if (known != total) fail("cannot reshape " + to_string(in) + " into " + to_string(target));
      return make_value("", V(0).dtype, out);
    }
    shaping::FreshDims fresh;
    const shaping::Shape r = shaping::Reshape(to_shape(in), target, fresh);   // the -1 is the exact quotient of the sizes
    const SymExpr& rest = r[static_cast<size_t>(unknown)];
    if (is_fresh(rest, in)) fail("cannot reshape " + to_string(in) + " into " + to_string(target) + ": " + total.str() + " is not a multiple of " + known.str());
    out[static_cast<size_t>(unknown)] = Dim(rest);
    return make_value("", V(0).dtype, out);
  }
  if (op == "Squeeze") {
    want_inputs(1, 2);
    const Dims in = D(0);
    std::set<int64_t> axes;
    if (present(1)) for (int64_t a : consts(1)) axes.insert(norm(op, a, static_cast<int64_t>(in.size())));
    for (size_t k = 0; k < in.size(); k++) {
      const bool drop = present(1) ? axes.count(static_cast<int64_t>(k)) != 0 : is_one(in[k]);
      if (drop && !is_one(in[k])) fail("cannot squeeze axis " + std::to_string(k) + " of shape " + to_string(in));
    }
    std::optional<std::vector<int64_t>> squeezed;
    if (present(1)) squeezed = std::vector<int64_t>(axes.begin(), axes.end());
    return make_value("", V(0).dtype, from_shape(shaping::Squeeze(to_shape(in), squeezed)));
  }
  if (op == "Unsqueeze") {
    want_inputs(2, 2);
    const Dims in = D(0);
    std::vector<int64_t> axes = consts(1);
    int64_t rank = static_cast<int64_t>(in.size() + axes.size());
    std::set<int64_t> at;
    for (int64_t a : axes) if (!at.insert(norm(op, a, rank)).second) fail("repeated axis");
    const std::optional<shaping::Shape> out = shaping::Unsqueeze(to_shape(in), std::vector<int64_t>(at.begin(), at.end()));
    if (!out) fail("the axes do not fit the rank");
    return make_value("", V(0).dtype, from_shape(*out));
  }
  if (op == "Expand") {
    want_inputs(2, 2);
    std::vector<int64_t> target = consts(1);
    for (int64_t d : target) if (d < 1) fail("bad dimension in shape " + to_string(target));
    return make_value("", V(0).dtype, bcast2(op, D(0), Graph::to_dims(target)));
  }
  if (reduces.count(op)) {
    want_inputs(1, 2);
    const Value& x = V(0);
    if (x.dtype == DType::Bool) fail("not defined for bool");
    if (op == "ReduceMean" && !is_float(x.dtype)) fail("float input needed");
    const Dims xd = D(0);
    const int64_t rank = static_cast<int64_t>(xd.size());
    std::set<int64_t> axes;
    if (present(1)) for (int64_t a : consts(1)) axes.insert(norm(op, a, rank));
    if (!present(1) || axes.empty()) for (int64_t k = 0; k < rank; k++) axes.insert(k);
    const bool keep = n.attr_int("keepdims", 1) != 0;
    // the axes are the ones named (normalized above), or all of them when none are (ONNX's rule for an absent or empty axes input)
    std::optional<std::vector<int64_t>> named;
    if (present(1) && !consts(1).empty()) named = std::vector<int64_t>(axes.begin(), axes.end());
    return make_value("", x.dtype, from_shape(shaping::Reduce(to_shape(xd), keep, named, false)));
  }
  if (op == "Softmax" || op == "LogSoftmax") {
    want_inputs(1, 1);
    if (!is_float(V(0).dtype)) fail("float input needed");
    norm(op, n.attr_int("axis", -1), static_cast<int64_t>(V(0).shape.size()));
    return make_value("", V(0).dtype, D(0));
  }
  if (op == "Slice") {
    want_inputs(3, 5);
    const Dims in = D(0);
    std::vector<int64_t> starts = consts(1), ends = consts(2), axes, steps;
    if (present(3)) axes = consts(3); else for (size_t k = 0; k < starts.size(); k++) axes.push_back(static_cast<int64_t>(k));
    if (present(4)) steps = consts(4); else steps.assign(starts.size(), 1);
    if (starts.size() != ends.size() || starts.size() != axes.size() || starts.size() != steps.size()) fail("starts, ends, axes and steps differ in length");
    std::set<int64_t> seen;
    for (size_t k = 0; k < starts.size(); k++) {
      int64_t ax = norm(op, axes[k], static_cast<int64_t>(in.size()));
      if (!seen.insert(ax).second) fail("repeated axis");
      if (steps[k] == 0) fail("step cannot be 0");
      if (in[static_cast<size_t>(ax)].is_symbol()) fail("slicing the symbolic dimension " + in[static_cast<size_t>(ax)].str() + " is not supported (its size is needed)");
      SliceIdx ix = slice_indices(in[static_cast<size_t>(ax)].size(), true, starts[k], true, ends[k], steps[k]);
      if (ix.count < 1) fail("the slice of axis " + std::to_string(ax) + " is empty (empty tensors are not supported)");
    }
    shaping::FreshDims fresh;
    const std::optional<shaping::Shape> out = shaping::Slice(to_shape(in), starts, ends, axes, steps, fresh);
    if (!out) fail("the slice does not fit the shape " + to_string(in));
    return make_value("", V(0).dtype, from_shape(*out));
  }
  if (op == "Pad") {
    want_inputs(2, 3);
    const Dims in = D(0);
    if (const Attribute* m = n.attr("mode")) if (m->s != "constant") fail("only mode constant is supported");
    std::vector<int64_t> pads = consts(1);
    if (pads.size() != 2 * in.size()) fail("pads must have 2 * rank = " + std::to_string(2 * in.size()) + " entries, got " + std::to_string(pads.size()));
    if (present(2)) {
      same_dtype(V(0), V(2));
      if (!V(2).shape.empty()) fail("constant_value must be a scalar");
      if (g.initializer(n.inputs[2]) == nullptr) fail("constant_value must be an initializer");
    }
    Dims out = in;
    for (size_t k = 0; k < in.size(); k++) {
      if (pads[k] < 0 || pads[k + in.size()] < 0) fail("negative pads (cropping) are not supported");
      out[k] = in[k] + Dim(pads[k] + pads[k + in.size()]);   // N + 1 for a symbol N: a polynomial
    }
    return make_value("", V(0).dtype, out);
  }
  if (op == "Concat") {
    want_inputs(1, 1000);
    if (!n.has_attr("axis")) fail("attribute axis is required");
    const int64_t rank = static_cast<int64_t>(V(0).shape.size());
    const int64_t axis = norm(op, n.attr_int("axis", 0), rank);
    Dims out = D(0);
    std::vector<shaping::Shape> ins;
    for (size_t k = 0; k < n.inputs.size(); k++) {
      same_dtype(V(0), V(k));
      if (static_cast<int64_t>(V(k).shape.size()) != rank) fail("inputs differ in rank");
      const Dims dk = D(k);
      for (int64_t d = 0; d < rank; d++)
        if (d != axis && dk[static_cast<size_t>(d)] != out[static_cast<size_t>(d)]) fail("shapes " + to_string(D(0)) + " and " + to_string(dk) + " differ off the axis");
      ins.push_back(to_shape(dk));
    }
    const std::optional<shaping::Shape> joined = shaping::Concat(ins, axis);   // the sizes along the axis add up: N + N is 2*N
    if (!joined) fail("cannot concatenate " + to_string(D(0)) + " along axis " + std::to_string(axis));
    return make_value("", V(0).dtype, from_shape(*joined));
  }
  if (op == "Gemm") {
    want_inputs(2, 3);
    const Value &a = V(0), &b = V(1);
    if (!is_float(a.dtype)) fail("float inputs needed, got " + std::string(name(a.dtype)));
    same_dtype(a, b);
    if (present(2)) same_dtype(a, V(2));
    if (a.shape.size() != 2 || b.shape.size() != 2) fail("A and B must be 2-D, got " + to_string(D(0)) + " and " + to_string(D(1)));
    const int64_t tA = n.attr_int("transA", 0), tB = n.attr_int("transB", 0);
    if ((tA != 0 && tA != 1) || (tB != 0 && tB != 1)) fail("transA and transB must be 0 or 1");
    const Dims A = tA ? Dims{D(0)[1], D(0)[0]} : D(0);
    const Dims B = tB ? Dims{D(1)[1], D(1)[0]} : D(1);
    if (A[1] != B[0]) fail("op(A) " + to_string(A) + " and op(B) " + to_string(B) + " do not align");
    const Dims out{A[0], B[1]};
    if (present(2) && !broadcasts_to(D(2), out)) fail("C " + to_string(D(2)) + " does not broadcast to " + to_string(out));
    const std::optional<shaping::Shape> product = shaping::Gemm(to_shape(D(0)), to_shape(D(1)), tA != 0, tB != 0);
    if (!product) fail("A and B must be 2-D");
    return make_value("", a.dtype, from_shape(*product));
  }
  if (op == "OneHot") {   // a constant depth (what an exported loss's target ids take)
    want_inputs(3, 3);
    const Value &ix = V(0), &vals = V(2);
    if (!is_int(ix.dtype)) fail("integer indices needed, got " + std::string(name(ix.dtype)));
    const std::vector<int64_t> depth = consts(1);
    if (depth.size() != 1 || depth[0] < 1) fail("depth must be a constant of one element, at least 1");
    int64_t nv = 1;
    for (const Dim& d : D(2)) nv *= d.size();
    if (nv != 2) fail("values must have two elements (off, on)");
    Dims d = D(0);
    const int64_t ax = norm(op, n.attr_int("axis", -1), static_cast<int64_t>(d.size()) + 1);
    d.insert(d.begin() + ax, Dim(depth[0]));
    return make_value("", vals.dtype, d);
  }
  if (op == "Gather") {
    want_inputs(2, 2);
    const Value &dv = V(0), &ix = V(1);
    if (dv.dtype == DType::Bool) fail("bool data is not supported");
    if (ix.dtype != DType::Int32 && ix.dtype != DType::Int64) fail("indices must be int32 or int64, got " + std::string(name(ix.dtype)));
    const Dims d = D(0);
    const int64_t r = static_cast<int64_t>(d.size());
    if (r < 1) fail("data must be at least 1-D");
    const int64_t ax = norm(op, n.attr_int("axis", 0), r);
    if (d[static_cast<size_t>(ax)].is_symbol()) fail("gathering along the symbolic dimension " + d[static_cast<size_t>(ax)].str() + " is not supported (the indices are checked against its size)");
    if (const Array* c = g.initializer(n.inputs[1]))   // constant indices are checked now; runtime ones cannot be
      for (const Scalar& s : c->data)
        if (s.i < -d[static_cast<size_t>(ax)].size() || s.i >= d[static_cast<size_t>(ax)].size()) fail("index " + std::to_string(s.i) + " is out of range for axis " + std::to_string(ax) + " of size " + std::to_string(d[static_cast<size_t>(ax)].size()));
    const std::optional<shaping::Shape> out = shaping::Gather(to_shape(d), to_shape(D(1)), ax);
    if (!out) fail("cannot gather along axis " + std::to_string(ax));
    return make_value("", dv.dtype, from_shape(*out));
  }
  if (op == "Conv" || op == "QLinearConv") {
    // QLinearConv: x, x_scale, x_zero_point, w, w_scale, w_zero_point, y_scale, y_zero_point, [B int32]
    const bool q = op == "QLinearConv";
    const size_t iw = q ? 3 : 1, ib = q ? 8 : 2;
    want_inputs(q ? 8 : 2, q ? 9 : 3);
    const Value &x = V(0), &w = V(iw);
    if (!q) {
      if (!is_float(x.dtype)) fail("float inputs needed, got " + std::string(name(x.dtype)));
      same_dtype(x, w);
      if (present(2)) same_dtype(x, V(2));
    } else {
      for (size_t k : {size_t(0), size_t(2), size_t(3), size_t(5), size_t(7)})
        if (!present(k) || V(k).dtype != DType::Int8) fail("input " + std::to_string(k) + " must be int8 (uint8 has no nfcuop dtype)");
      for (size_t k : {size_t(1), size_t(4), size_t(6)})
        if (V(k).dtype != DType::Float32) fail("the scales must be float32");
      for (size_t k : {size_t(1), size_t(2), size_t(6), size_t(7)})
        if (!one_element(D(k))) fail("the activations' scales and zero points must be per tensor");
      if (present(ib) && V(ib).dtype != DType::Int32) fail("B must be int32");
    }
    if (x.shape.size() < 3) fail("X must be (N, C, D1, ...) with at least one spatial axis, got " + to_string(D(0)));
    if (w.shape.size() != x.shape.size()) fail("W " + to_string(D(iw)) + " must have the rank of X " + to_string(D(0)));
    // N may be symbolic (it passes through); C, the kernel and the spatial sizes must be integers
    const Shape xs = static_sizes(op, D(0), 1, "X"), ws = static_sizes(op, D(iw), 0, "W");
    const int64_t group = n.attr_int("group", 1), C = xs[0], M = ws[0];
    if (group < 1 || C % group != 0 || M % group != 0) fail("group " + std::to_string(group) + " must divide the channels C=" + std::to_string(C) + " and M=" + std::to_string(M));
    if (ws[1] != C / group) fail("W has " + std::to_string(ws[1]) + " input channels per group, expected C/group = " + std::to_string(C / group));
    Shape kernel(ws.begin() + 2, ws.end());
    if (n.has_attr("kernel_shape") && n.attr_ints("kernel_shape") != kernel) fail("kernel_shape does not match the spatial shape of W " + to_string(D(iw)));
    if (q)
      for (size_t k : {size_t(4), size_t(5)})
        if (!one_element(D(k)) && D(k) != Graph::to_dims(Shape{M})) fail("the weights' scales and zero points must be per tensor or [M]");
    if (present(ib) && D(ib) != Graph::to_dims(Shape{M})) fail("B must have shape [M] = [" + std::to_string(M) + "]");
    Window win = window(n, Shape(xs.begin() + 1, xs.end()), kernel, false);
    shaping::WindowAttrs attrs;
    attrs.strides = win.strides;
    attrs.dilations = win.dilations;
    attrs.pads = win.pads_begin;   // the rules take ONNX's layout: all begins, then all ends
    attrs.pads.insert(attrs.pads.end(), win.pads_end.begin(), win.pads_end.end());
    shaping::FreshDims fresh;
    const std::optional<shaping::Shape> out = shaping::Conv(to_shape(D(0)), to_shape(D(iw)), attrs, fresh);
    if (!out) fail("cannot compute the output shape");
    return make_value("", q ? DType::Int8 : x.dtype, from_shape(*out));
  }
  if (op == "Flatten") {
    // [d0..dn] -> [prod(d0..da-1), prod(da..dn)], a = axis (default 1; -rank..rank)
    want_inputs(1, 1);
    const Dims xd = D(0);
    const int64_t rank = static_cast<int64_t>(xd.size()), axis = n.attr_int("axis", 1), a = axis < 0 ? axis + rank : axis;
    if (a < 0 || a > rank) fail("axis " + std::to_string(axis) + " is out of range for rank " + std::to_string(rank));
    Dims out{Dim(1), Dim(1)};
    for (int64_t k = 0; k < rank; k++) out[k < a ? 0 : 1] = out[k < a ? 0 : 1] * xd[static_cast<size_t>(k)];
    return make_value("", V(0).dtype, out);
  }
  if (op == "GlobalAveragePool") {
    want_inputs(1, 1);
    const Value& x = V(0);
    if (!is_float(x.dtype)) fail("float input needed, got " + std::string(name(x.dtype)));
    Dims out = D(0);
    if (out.size() < 3) fail("X must be (N, C, D1, ...) with at least one spatial axis, got " + to_string(D(0)));
    static_sizes(op, out, 1, "X");
    for (size_t k = 2; k < out.size(); k++) out[k] = Dim(1);
    return make_value("", x.dtype, out);
  }
  if (op == "MaxPool" || op == "AveragePool") {
    want_inputs(1, 1);
    const Value& x = V(0);
    if (!is_float(x.dtype) && !(op == "MaxPool" && x.dtype == DType::Int8)) fail("float input needed, got " + std::string(name(x.dtype)));
    if (x.shape.size() < 3) fail("X must be (N, C, D1, ...) with at least one spatial axis, got " + to_string(D(0)));
    if (!n.has_attr("kernel_shape")) fail("attribute kernel_shape is required");
    const size_t d = x.shape.size() - 2;
    Shape kernel = per_axis(n, "kernel_shape", d, 1, true);
    if (op == "AveragePool" && n.has_attr("dilations")) fail("AveragePool has no dilations attribute");
    const Dims xd = D(0);
    const Shape xs = static_sizes(op, xd, 1, "X");   // N may be symbolic; C and the spatial sizes are integers
    Window win = window(n, Shape(xs.begin() + 1, xs.end()), kernel, n.attr_int("ceil_mode", 0) != 0);
    for (size_t k = 0; k < d; k++)   // a window that lies only in the padding has no value: refused
      if (win.pads_begin[k] >= win.dilations[k] * (kernel[k] - 1) + 1 || win.pads_end[k] >= win.dilations[k] * (kernel[k] - 1) + 1)
        fail("pads of axis " + std::to_string(k) + " reach a whole window (pads must be smaller than the kernel extent)");
    shaping::WindowAttrs attrs;
    attrs.strides = win.strides;
    attrs.dilations = win.dilations;
    attrs.pads = win.pads_begin;
    attrs.pads.insert(attrs.pads.end(), win.pads_end.begin(), win.pads_end.end());
    shaping::FreshDims fresh;
    const std::optional<shaping::Shape> out = shaping::Pool(to_shape(xd), kernel, attrs, fresh);
    if (!out) fail("cannot compute the output shape");
    return make_value("", x.dtype, from_shape(*out));
  }
  if (op == "BatchNormalization") {
    want_inputs(5, 5);
    const Value& x = V(0);
    if (!is_float(x.dtype)) fail("float input needed, got " + std::string(name(x.dtype)));
    if (x.shape.size() < 2) fail("X must be (N, C, D1, ...), got " + to_string(D(0)));
    if (n.attr_int("training_mode", 0) != 0) fail("training_mode=1 is not supported (inference only: training_mode=0)");
    const Dim C = D(0)[1];
    for (size_t k = 1; k < 5; k++) {   // scale, B, input_mean, input_var: [C]
      same_dtype(x, V(k));
      if (D(k) != Dims{C}) fail("parameter " + std::to_string(k) + " must have shape [C] = [" + C.str() + "], got " + to_string(D(k)));
    }
    return make_value("", x.dtype, D(0));
  }
  if (op == "InstanceNormalization") {
    want_inputs(3, 3);
    const Value& x = V(0);
    if (!is_float(x.dtype)) fail("float input needed, got " + std::string(name(x.dtype)));
    if (x.shape.size() < 3) fail("input must be (N, C, D1, ...) with at least one spatial axis, got " + to_string(D(0)));
    const Dim C = D(0)[1];
    for (size_t k = 1; k < 3; k++) {   // scale, B: [C]
      same_dtype(x, V(k));
      if (D(k) != Dims{C}) fail("scale and B must have shape [C] = [" + C.str() + "], got " + to_string(D(k)));
    }
    return make_value("", x.dtype, D(0));
  }
  if (op == "LayerNormalization") {
    want_inputs(2, 3);
    const Value& x = V(0);
    if (!is_float(x.dtype)) fail("float input needed, got " + std::string(name(x.dtype)));
    const Dims xd = D(0);
    const int64_t r = static_cast<int64_t>(xd.size());
    const int64_t axis = norm(op, n.attr_int("axis", -1), r);
    const Dims normalized(xd.begin() + axis, xd.end());   // Scale and B have this shape
    same_dtype(x, V(1));
    if (D(1) != normalized) fail("Scale must have the normalized shape " + to_string(normalized) + ", got " + to_string(D(1)));
    if (present(2)) {
      same_dtype(x, V(2));
      if (D(2) != normalized) fail("B must have the normalized shape " + to_string(normalized) + ", got " + to_string(D(2)));
    }
    return make_value("", x.dtype, xd);
  }
  if (op == "QuantizeLinear" || op == "DequantizeLinear") {
    // QuantizeLinear-13: y = saturate(round(x / y_scale) + y_zero_point), the division rounded to nearest with ties to even and
    // saturated to [-128, 127] for int8; x is float32 (or int32, not supported here), y_scale float32, y_zero_point int8 or uint8
    // and optional: omitted, the output is uint8, which nfcuop has no dtype for.
    // DequantizeLinear-13: y = (x - x_zero_point) * x_scale in float32; x int8, uint8 or int32 (int32 has no zero point: it is
    // supposed to be 0), x_scale float32, x_zero_point optional (0) and of x's type.
    // Both: the scale and the zero point have the same shape, a scalar (per tensor) or 1-D along `axis` (default 1, per axis).
    const bool q = op == "QuantizeLinear";
    want_inputs(2, 3);
    for (const Attribute& a : n.attrs)
      if (a.name != "axis") fail("attribute " + a.name + " is not supported (only axis: saturate, block_size and output_dtype came with opsets 19 and 21, and hir writes opset 18)");
    const Value& x = V(0);
    if (q && x.dtype != DType::Float32) fail("x must be float32, got " + std::string(name(x.dtype)) + (x.dtype == DType::Int32 ? " (int32 x is not supported)" : ""));
    if (!q && x.dtype != DType::Int8 && x.dtype != DType::Int32) fail("x must be int8 or int32, got " + std::string(name(x.dtype)) + " (uint8 has no nfcuop dtype)");
    if (V(1).dtype != DType::Float32) fail("the scale must be float32, got " + std::string(name(V(1).dtype)));
    const int64_t axis = n.attr_int("axis", 1);
    const Dims xd = D(0);
    quant_param_shape(op, "the scale", D(1), xd, axis);
    if (present(2)) {
      const DType zt = q ? DType::Int8 : x.dtype;
      if (V(2).dtype != zt) fail("the zero point must be " + std::string(name(zt)) + ", got " + name(V(2).dtype));
      if (D(2) != D(1) && !(one_element(D(1)) && one_element(D(2)))) fail("the zero point " + to_string(D(2)) + " and the scale " + to_string(D(1)) + " must have the same shape");
      if (!q && x.dtype == DType::Int32 && !zero_initializer(g, n.inputs[2])) fail("an int32 x has no zero point (it must be absent or a constant 0)");
    } else if (q) {
      fail("y_zero_point is omitted, which makes the output uint8; nfcuop has no uint8 dtype: give an int8 y_zero_point");
    }
    return make_value("", q ? DType::Int8 : DType::Float32, xd);
  }
  if (op == "MatMulInteger" || op == "QLinearMatMul") {
    // MatMulInteger-10: (A - a_zero_point) @ (B - b_zero_point) in int32, A and B int8 or uint8, the zero points optional (0), of
    // the operand's type, a scalar (per tensor) or 1-D: per row of a 2-D A ([M]) and per column of a 2-D B ([N]).
    // QLinearMatMul-10: inputs a, a_scale, a_zero_point, b, b_scale, b_zero_point, y_scale, y_zero_point (all required); the int32
    // product of MatMulInteger, requantized: y = saturate(round(acc * (a_scale * b_scale / y_scale)) + y_zero_point), int8.
    // The scales are float32 and have their zero point's shape; y's are scalars.
    // Here both operands are int8 and at least 2-D (numpy's batch broadcasting); uint8 has no nfcuop dtype.
    const bool ql = op == "QLinearMatMul";
    if (ql) want_inputs(8, 8); else want_inputs(2, 4);
    const size_t ia = 0, ib = ql ? 3 : 1;
    for (size_t k : {ia, ib})
      if (V(k).dtype != DType::Int8) fail(std::string(k == ia ? "A" : "B") + " must be int8, got " + name(V(k).dtype) + " (uint8 has no nfcuop dtype)");
    const Dims da = D(ia), db = D(ib);
    if (da.size() < 2 || db.size() < 2) fail("A and B must be at least 2-D, got " + to_string(da) + " and " + to_string(db));
    const Dims out = matmul_dims(op, da, db);
    // a quantization parameter of A (rows: [M]) or B (columns: [N]) or y (a scalar only)
    auto param = [&](size_t k, DType dt, const char* what, const Dims* operand, bool rows) {
      if (!present(k)) return;
      if (V(k).dtype != dt) fail(std::string(what) + " must be " + name(dt) + ", got " + name(V(k).dtype));
      const Dims p = D(k);
      if (p.empty() || (p.size() == 1 && p[0] == Dim(1))) return;
      if (operand == nullptr) fail(std::string(what) + " must be a scalar, got " + to_string(p));
      if (operand->size() != 2 || p.size() != 1 || p[0] != (*operand)[rows ? 0 : 1])
        fail(std::string(what) + " must be a scalar or, for a 2-D operand, 1-D of its " + (rows ? "rows" : "columns") + " count; got " + to_string(p) + " for " + to_string(*operand));
    };
    if (ql) {
      param(1, DType::Float32, "a_scale", &da, true);
      param(2, DType::Int8, "a_zero_point", &da, true);
      param(4, DType::Float32, "b_scale", &db, false);
      param(5, DType::Int8, "b_zero_point", &db, false);
      param(6, DType::Float32, "y_scale", nullptr, false);
      param(7, DType::Int8, "y_zero_point", nullptr, false);
      if (D(1) != D(2) || D(4) != D(5)) fail("a scale and its zero point must have the same shape");
      return make_value("", DType::Int8, out);
    }
    param(2, DType::Int8, "a_zero_point", &da, true);
    param(3, DType::Int8, "b_zero_point", &db, false);
    return make_value("", DType::Int32, out);
  }
  if (op == "QLinearAdd" || op == "QLinearAveragePool" || op == "QLinearGlobalAveragePool" || op == "QGemm" || op == "QLinearSoftmax") {
    auto int8 = [&](size_t k) { if (!present(k) || V(k).dtype != DType::Int8) fail("input " + std::to_string(k) + " must be int8 (uint8 has no nfcuop dtype)"); };
    auto scale = [&](size_t k) { if (!present(k) || V(k).dtype != DType::Float32 || !one_element(D(k))) fail("input " + std::to_string(k) + " must be a float32 scale of one element"); };
    auto zero = [&](size_t k) { int8(k); if (!one_element(D(k))) fail("input " + std::to_string(k) + " must be a zero point of one element"); };
    if (op == "QLinearAdd") {   // A, A_scale, A_zero_point, B, B_scale, B_zero_point, C_scale, C_zero_point
      want_inputs(8, 8);
      for (size_t k : {size_t(0), size_t(3)}) int8(k);
      for (size_t k : {size_t(1), size_t(4), size_t(6)}) scale(k);
      for (size_t k : {size_t(2), size_t(5), size_t(7)}) zero(k);
      const Shape a = static_sizes(op, D(0), 0, "A"), b = static_sizes(op, D(3), 0, "B");
      Shape out(std::max(a.size(), b.size()), 1);
      for (size_t k = 0; k < out.size(); k++) {
        const int64_t x = k < out.size() - a.size() ? 1 : a[k - (out.size() - a.size())], y = k < out.size() - b.size() ? 1 : b[k - (out.size() - b.size())];
        if (x != y && x != 1 && y != 1) fail("cannot broadcast " + to_string(D(0)) + " with " + to_string(D(3)));
        out[k] = x == 1 ? y : x;
      }
      return make_value("", DType::Int8, Graph::to_dims(out));
    }
    if (op == "QGemm") {   // A, A_scale, A_zero_point, B, B_scale, B_zero_point, Bias, Y_scale, Y_zero_point
      want_inputs(9, 9);
      int8(0); int8(3); scale(1); zero(2); scale(7); zero(8);
      if (present(6) && V(6).dtype != DType::Int32) fail("Bias must be int32");
      if (n.attr_float("alpha", 1.0) != 1.0) fail("alpha is not supported");
      Shape a = static_sizes(op, D(0), 0, "A"), b = static_sizes(op, D(3), 0, "B");
      if (a.size() != 2 || b.size() != 2) fail("A and B must be 2-D");
      if (n.attr_int("transA", 0) != 0) std::swap(a[0], a[1]);
      if (n.attr_int("transB", 0) != 0) std::swap(b[0], b[1]);
      if (a[1] != b[0]) fail("A " + to_string(D(0)) + " and B " + to_string(D(3)) + " do not multiply");
      if (V(4).dtype != DType::Float32 || V(5).dtype != DType::Int8 || (!one_element(D(4)) && D(4) != Graph::to_dims(Shape{b[1]})) || (!one_element(D(5)) && D(5) != Graph::to_dims(Shape{b[1]})))
        fail("B's scale and zero point must be per tensor or per column of the product");
      return make_value("", DType::Int8, Graph::to_dims(Shape{a[0], b[1]}));
    }
    // x, x_scale, x_zero_point, y_scale, y_zero_point
    want_inputs(5, 5);
    int8(0); scale(1); zero(2); scale(3); zero(4);
    if (op == "QLinearSoftmax") {
      const int64_t rank = static_cast<int64_t>(D(0).size()), axis = n.attr_int("axis", -1), a = axis < 0 ? axis + rank : axis;
      if (a < 0 || a >= rank) fail("axis " + std::to_string(axis) + " is out of range for rank " + std::to_string(rank));
      // before opset 13 the axes from `axis` on are one; only the last axis means the same in both
      if (n.attr_int("opset", 13) < 13 && a != rank - 1) fail("opset below 13 only on the last axis");
      return make_value("", DType::Int8, D(0));
    }
    if (n.attr_int("channels_last", 0) != 0) fail("channels_last is not supported");
    const Shape x = static_sizes(op, D(0), 0, "X");
    if (x.size() < 3) fail("X must be (N, C, D1, ...) with at least one spatial axis, got " + to_string(D(0)));
    Shape out = x;
    if (op == "QLinearGlobalAveragePool") {
      for (size_t k = 2; k < out.size(); k++) out[k] = 1;
    } else {
      if (!n.has_attr("kernel_shape")) fail("attribute kernel_shape is required");
      const Shape kernel = per_axis(n, "kernel_shape", x.size() - 2, 1, true);
      const Window win = window(n, Shape(x.begin() + 2, x.end()), kernel, false);
      if (n.attr_int("ceil_mode", 0) != 0) fail("ceil_mode is not supported");
      for (size_t k = 0; k < kernel.size(); k++)
        out[2 + k] = (x[2 + k] + win.pads_begin[k] + win.pads_end[k] - win.dilations[k] * (kernel[k] - 1) - 1) / win.strides[k] + 1;
    }
    return make_value("", DType::Int8, Graph::to_dims(out));
  }
  return fail("unsupported operator");
}

}  // namespace

int Graph::add_node(const std::string& op, std::vector<int> inputs, std::vector<Attribute> attrs, const std::string& out_name) {
  return add_node_named(op, std::move(inputs), std::move(attrs), out_name, "");
}

int Graph::add_node_named(const std::string& op, std::vector<int> inputs, std::vector<Attribute> attrs, const std::string& out_name, const std::string& node_name) {
  Node n;
  n.op = op;
  n.inputs = std::move(inputs);
  n.attrs = std::move(attrs);
  for (int in : n.inputs) if (in >= static_cast<int>(values_.size()) || in < -1) throw Error(op + ": no such input value " + std::to_string(in));
  while (!n.inputs.empty() && n.inputs.back() < 0) n.inputs.pop_back();  // trailing omitted optionals
  Value v = infer(*this, n);
  n.output = new_value(out_name, v.dtype, dims_of(v));
  n.outputs = {n.output};
  append(std::move(n), node_name);
  return nodes_.back().output;
}

void Graph::append(Node n, const std::string& node_name) {
  n.name = node_name.empty() || node_names_.count(node_name) ? "node_" + std::to_string(nodes_.size()) : node_name;   // an imported node keeps its name
  while (node_names_.count(n.name)) n.name += "_";
  node_names_[n.name] = 1;
  for (int o : n.outputs) producer_[static_cast<size_t>(o)] = static_cast<int>(nodes_.size());
  nodes_.push_back(std::move(n));
}

// ---- custom operators ----

static std::map<std::pair<std::string, std::string>, CustomOp>& custom_ops() {
  static std::map<std::pair<std::string, std::string>, CustomOp> m;
  return m;
}

void register_custom_op(const std::string& domain, const std::string& op, CustomOp impl) {
  if (domain.empty() || domain == "ai.onnx") throw Error("hir: a custom operator needs a domain of its own (" + op + ")");
  if (!impl.infer) throw Error("hir: the custom operator " + domain + "::" + op + " has no shape inference");
  custom_ops()[{domain, op}] = std::move(impl);
}

const CustomOp* find_custom_op(const std::string& domain, const std::string& op) {
  auto it = custom_ops().find({domain, op});
  return it == custom_ops().end() ? nullptr : &it->second;
}

std::vector<int> Graph::add_custom_node(const std::string& domain, const std::string& op, std::vector<int> inputs, std::vector<Attribute> attrs,
                                        const std::vector<std::string>& out_names, const std::string& node_name) {
  const std::string what = domain + "::" + op;
  const CustomOp* c = find_custom_op(domain, op);
  if (!c) throw Error("hir: the custom operator " + what + " is not registered");
  Node n;
  n.op = op;
  n.domain = domain;
  n.inputs = std::move(inputs);
  n.attrs = std::move(attrs);
  std::vector<TensorType> in;
  for (int id : n.inputs) in.push_back({value(id).dtype, dims(id)});   // an omitted input is an Error: there are no optional ones
  const std::vector<TensorType> out = c->infer(n, in);
  if (out.empty()) throw Error(what + ": no outputs");
  if (out_names.size() > out.size()) throw Error(what + ": has " + std::to_string(out.size()) + " outputs, given " + std::to_string(out_names.size()) + " names");
  const std::vector<std::pair<int, int>> in_place = c->in_place ? c->in_place(n) : std::vector<std::pair<int, int>>();
  for (const auto& p : in_place) {
    if (p.first < 0 || p.second < 0 || p.first >= static_cast<int>(out.size()) || p.second >= static_cast<int>(in.size())) throw Error(what + ": in_place names no output or no input");
    for (const auto& q : in_place)
      if (&q != &p && (q.first == p.first || q.second == p.second)) throw Error(what + ": in_place names an output or an input twice");
    const TensorType &o = out[static_cast<size_t>(p.first)], &i = in[static_cast<size_t>(p.second)];
    if (o.dtype != i.dtype || o.shape != i.shape) throw Error(what + ": output " + std::to_string(p.first) + " is in the place of input " + std::to_string(p.second) + ", of another type");
  }
  for (size_t k = 0; k < out_names.size(); k++)   // before anything is added
    if (!out_names[k].empty() && (names_.count(out_names[k]) || std::count(out_names.begin(), out_names.end(), out_names[k]) > 1)) throw Error("hir: duplicate value name " + out_names[k]);
  for (size_t k = 0; k < out.size(); k++) n.outputs.push_back(new_value(k < out_names.size() ? out_names[k] : "", out[k].dtype, out[k].shape));
  n.output = n.outputs[0];
  const std::vector<int> ids = n.outputs;
  append(std::move(n), node_name);
  return ids;
}

// ---- text ----

std::string Graph::str() const {
  std::string out;
  for (int in : inputs_) out += "input %" + values_[in].name + " : " + name(values_[in].dtype) + to_string(dims_of(values_[in])) + "\n";
  for (const auto& kv : inits_) out += "const %" + values_[kv.first].name + " : " + name(kv.second.dtype) + to_string(kv.second.shape) + "\n";
  for (const Node& n : nodes_) {
    for (size_t k = 0; k < n.outputs.size(); k++) out += (k ? ", %" : "%") + values_[static_cast<size_t>(n.outputs[k])].name;
    out += " = " + (n.domain.empty() ? "" : n.domain + "::") + n.op + "(";
    for (size_t k = 0; k < n.inputs.size(); k++) out += (k ? ", " : "") + (n.inputs[k] < 0 ? std::string("_") : "%" + values_[n.inputs[k]].name);
    out += ")";
    for (const Attribute& a : n.attrs) {
      out += " " + a.name + "=";
      if (a.kind == AttrKind::Int) out += std::to_string(a.i);
      else if (a.kind == AttrKind::Ints) out += to_string(a.ints);
      else if (a.kind == AttrKind::Float) out += std::to_string(a.f);
      else if (a.kind == AttrKind::Floats) { out += "["; for (size_t k = 0; k < a.floats.size(); k++) out += (k ? "," : "") + std::to_string(a.floats[k]); out += "]"; }
      else if (a.kind == AttrKind::Tensor) out += std::string(name(a.t.dtype)) + to_string(a.t.shape);
      else out += "\"" + a.s + "\"";
    }
    for (size_t k = 0; k < n.outputs.size(); k++) {
      const Value& v = values_[static_cast<size_t>(n.outputs[k])];
      out += (k ? ", " : " : ") + std::string(name(v.dtype)) + to_string(dims_of(v));
    }
    out += "\n";
  }
  return out;
}

// ---- ONNX export (a hand-written protobuf writer for the few messages needed) ----

namespace {

struct PB {
  std::string b;
  void varint(uint64_t v) {
    while (v >= 0x80) { b.push_back(static_cast<char>(v | 0x80)); v >>= 7; }
    b.push_back(static_cast<char>(v));
  }
  void tag(int field, int wire) { varint(static_cast<uint64_t>(field) << 3 | static_cast<uint64_t>(wire)); }
  void i64(int field, int64_t v) { tag(field, 0); varint(static_cast<uint64_t>(v)); }
  void f32(int field, float v) { tag(field, 5); b.append(reinterpret_cast<const char*>(&v), 4); }
  void bytes(int field, const std::string& s) { tag(field, 2); varint(s.size()); b += s; }
  void msg(int field, const PB& m) { bytes(field, m.b); }
};

std::string raw_data(const Array& a) {
  std::string out;
  for (const Scalar& s : a.data) {
    switch (a.dtype) {
      case DType::Bool: out.push_back(s.i ? 1 : 0); break;
      case DType::Int32: { int32_t v = static_cast<int32_t>(s.i); out.append(reinterpret_cast<const char*>(&v), 4); break; }
      case DType::Int64: { int64_t v = s.i; out.append(reinterpret_cast<const char*>(&v), 8); break; }
      case DType::Int8: { int8_t v = static_cast<int8_t>(s.i); out.append(reinterpret_cast<const char*>(&v), 1); break; }
      case DType::Float32: { float v = static_cast<float>(s.f); out.append(reinterpret_cast<const char*>(&v), 4); break; }
      case DType::Float64: { double v = s.f; out.append(reinterpret_cast<const char*>(&v), 8); break; }
    }
  }
  return out;
}

// A TensorProto: dims, data_type, name (if any) and raw_data.
PB tensor_proto(const std::string& name, const Array& a) {
  PB t;
  for (int64_t d : a.shape) t.i64(1, d);
  t.i64(2, onnx_dtype(a.dtype));
  if (!name.empty()) t.bytes(8, name);
  t.bytes(9, raw_data(a));
  return t;
}

// A polynomial dimension (4*N) has no ONNX field of its own. It is written under a fresh dim_param name ("poly0", "poly1", ...,
// never a symbol of the graph), and its exact text is kept in the model's metadata_props under "nfcuop.dim_expr.<name>", where the
// reader finds it. poly maps the text to its name, so every dimension with the same polynomial gets the same name.
using PolyNames = std::map<std::string, std::string>;

std::string poly_name(PolyNames& poly, const std::string& text, const std::set<std::string>& taken) {
  auto it = poly.find(text);
  if (it != poly.end()) return it->second;
  std::string name;
  for (size_t k = poly.size();; k++) {
    name = "poly" + std::to_string(k);
    if (!taken.count(name)) break;
  }
  poly[text] = name;
  return name;
}

PB value_info(const Value& v, PolyNames& poly, const std::set<std::string>& taken) {
  PB dims;
  for (size_t k = 0; k < v.shape.size(); k++) {
    PB dim;
    if (!v.syms.empty() && !v.syms[k].empty()) dim.bytes(2, v.syms[k]);  // dim_param: a symbol
    else if (!v.exprs.empty() && v.exprs[k].is_symbol()) dim.bytes(2, poly_name(poly, v.exprs[k].str(), taken));  // dim_param: a polynomial
    else dim.i64(1, v.shape[k]);  // dim_value
    dims.msg(1, dim);
  }
  PB tensor;
  tensor.i64(1, onnx_dtype(v.dtype));
  tensor.msg(2, dims);
  PB type;
  type.msg(1, tensor);
  PB vi;
  vi.bytes(1, v.name);
  vi.msg(2, type);
  return vi;
}

}  // namespace

bool is_onnx_operator(const std::string& op) {
  static const std::set<std::string> not_onnx = {"Log2", "Log10", "Expm1", "Log1p", "Atan2", "BitwiseLeftShift", "BitwiseRightShift"};
  return not_onnx.count(op) == 0 && !is_contrib_operator(op);
}

bool is_contrib_operator(const std::string& op) {
  static const std::set<std::string> contrib = {"QLinearAdd", "QLinearAveragePool", "QLinearGlobalAveragePool", "QGemm", "QLinearSoftmax"};
  return contrib.count(op) != 0;
}

std::string Graph::to_onnx(const std::vector<int>& outputs, const std::string& graph_name) const {
  if (outputs.empty()) throw Error("hir: to_onnx needs at least one output");
  std::set<int> need_values(outputs.begin(), outputs.end());
  if (need_values.size() != outputs.size()) throw Error("hir: to_onnx outputs must be distinct");
  for (int o : outputs) {
    value(o);
    if (producer_[o] < 0) throw Error("hir: output " + values_[o].name + " is an input or an initializer; pass it through Identity");
  }
  std::vector<bool> need_node(nodes_.size(), false);
  for (size_t k = nodes_.size(); k-- > 0;) {  // nodes are in topological order
    bool needed = false;
    for (int o : nodes_[k].outputs) needed = needed || need_values.count(o) != 0;
    if (!needed) continue;
    need_node[k] = true;
    for (int in : nodes_[k].inputs) if (in >= 0) need_values.insert(in);
  }
  PB graph;
  std::set<std::string> domains;
  for (size_t k = 0; k < nodes_.size(); k++) {
    if (!need_node[k]) continue;
    const Node& n = nodes_[k];
    if (n.domain.empty() && !is_onnx_operator(n.op) && !is_contrib_operator(n.op)) throw Error("hir: " + n.op + " has no ONNX operator, so the graph cannot be exported to ONNX");
    PB node;
    for (int in : n.inputs) node.bytes(1, in < 0 ? "" : values_[in].name);
    for (int o : n.outputs) node.bytes(2, values_[static_cast<size_t>(o)].name);
    node.bytes(3, n.name);
    node.bytes(4, n.op);
    const std::string domain = n.domain.empty() && is_contrib_operator(n.op) ? "com.microsoft" : n.domain;
    if (!domain.empty()) { node.bytes(7, domain); domains.insert(domain); }
    for (const Attribute& a : n.attrs) {
      PB at;
      at.bytes(1, a.name);
      if (a.kind == AttrKind::Int) { at.i64(3, a.i); at.i64(20, 2); }
      else if (a.kind == AttrKind::Ints) { for (int64_t v : a.ints) at.i64(8, v); at.i64(20, 7); }
      else if (a.kind == AttrKind::String) { at.bytes(4, a.s); at.i64(20, 3); }
      else if (a.kind == AttrKind::Float) { at.f32(2, static_cast<float>(a.f)); at.i64(20, 1); }
      else if (a.kind == AttrKind::Floats) { for (double v : a.floats) at.f32(7, static_cast<float>(v)); at.i64(20, 6); }
      else { at.msg(5, tensor_proto("", a.t)); at.i64(20, 4); }
      node.msg(5, at);
    }
    graph.msg(1, node);
  }
  graph.bytes(2, graph_name);
  for (const auto& kv : inits_) {
    if (!need_values.count(kv.first)) continue;
    graph.msg(5, tensor_proto(values_[kv.first].name, kv.second));
  }
  PolyNames poly;
  const std::vector<std::string> syms = symbols();
  const std::set<std::string> taken(syms.begin(), syms.end());
  for (int in : inputs_) if (need_values.count(in)) graph.msg(11, value_info(values_[in], poly, taken));
  for (int o : outputs) graph.msg(12, value_info(values_[o], poly, taken));
  PB opset;
  opset.bytes(1, "");
  opset.i64(2, 18);
  PB model;
  model.i64(1, 8);  // ir_version
  model.bytes(2, "nfcuop");
  model.msg(7, graph);
  model.msg(8, opset);
  for (const std::string& d : domains) {
    PB own;
    own.bytes(1, d);
    own.i64(2, 1);
    model.msg(8, own);
  }
  for (const auto& kv : poly) {  // metadata_props: the text of each polynomial dim_param
    PB entry;
    entry.bytes(1, "nfcuop.dim_expr." + kv.second);
    entry.bytes(2, kv.first);
    model.msg(14, entry);
  }
  return model.b;
}

}  // namespace hir
}  // namespace nfcuop
