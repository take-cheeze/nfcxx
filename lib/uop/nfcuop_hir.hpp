// nfcuop::hir: a high-level graph in the shape of ONNX (opset 18): tensors with static shapes, one node per
// operator with ONNX's names, inputs and attributes (Reshape takes its shape as a constant input, ReduceSum its
// axes, and so on), shape and dtype inference, an exporter to an ONNX ModelProto and a reader for one (merge_onnx). The numpy-like API
// (nfcuop_np.hpp) builds this graph; Lowerer turns it into UOps (nfcuop_ut.hpp) for evaluation, so a model can be
// exported to ONNX before it is lowered, from the same graph that is run here.
//
//   nfcuop::hir::Graph g;
//   int x = g.add_input("x", DType::Float32, {2, 3});
//   int w = g.add_initializer("w", Array::from_doubles(DType::Float32, {3, 4}, ...));
//   int y = g.add_node("MatMul", {x, w});
//   std::string onnx = g.to_onnx({y});          // bytes of a ModelProto; write them to a .onnx file
//
// Supported operators: Identity Cast Neg Abs Relu Not Sqrt Exp Log Sin Cos Tanh Sigmoid Erf Add Sub Mul Div Mod Max Min
// Acos Acosh Asin Asinh Atan Atanh Cosh Sinh Tan Round (ONNX), and Log2 Log10 Expm1 Log1p Atan2 BitwiseLeftShift BitwiseRightShift,
// which are not ONNX operators: they compute and lower, but to_onnx refuses a graph that needs one (is_onnx_operator).
// And Or Xor BitwiseAnd BitwiseOr BitwiseXor Equal Less Greater LessOrEqual GreaterOrEqual Where Clip MatMul Gemm
// Transpose Reshape Squeeze Unsqueeze Expand ReduceSum ReduceMean ReduceMax ReduceMin Softmax LogSoftmax Slice Concat Pad (mode constant)
// Pow Floor Ceil IsNaN IsInf CumSum ReduceProd ArgMax ArgMin Tile Gather Conv MaxPool AveragePool BatchNormalization (inference)
// InstanceNormalization LayerNormalization Flatten GlobalAveragePool, and the int8 quantization operators QuantizeLinear DequantizeLinear (per tensor and per
// axis) MatMulInteger QLinearMatMul QLinearConv (ONNX's versions 13 and 10), the com.microsoft ones of is_contrib_operator, MaxPool of int8 ( there is no uint8 dtype: the reader takes a uint8 tensor that only quantization reads as int8 less by 128) (see the operator
// notes in nfcuop_lower.cpp for their lowering and cost). A dimension may be
// a symbol (ONNX dim_param, e.g. "N"): see Dim, Graph::bind and Evaluator below. Everything is static once the symbols are bound.
// See docs/notes/uop.md.
#pragma once
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "nfcuop.hpp"
#include "nfcuop_sym_expr.hpp"
#include "nfcuop_ut.hpp"

namespace nfcuop {
namespace hir {

enum class AttrKind { Int, Ints, String, Float, Floats, Tensor };
struct Attribute {
  std::string name;
  AttrKind kind = AttrKind::Int;
  int64_t i = 0;
  std::vector<int64_t> ints;
  std::string s;
  double f = 0;             // Float (stored as an ONNX float: 32 bits)
  std::vector<double> floats;
  Array t;                  // Tensor
  static Attribute Int(const std::string& name, int64_t v) { Attribute a; a.name = name; a.kind = AttrKind::Int; a.i = v; return a; }
  static Attribute Ints(const std::string& name, std::vector<int64_t> v) { Attribute a; a.name = name; a.kind = AttrKind::Ints; a.ints = std::move(v); return a; }
  static Attribute String(const std::string& name, const std::string& v) { Attribute a; a.name = name; a.kind = AttrKind::String; a.s = v; return a; }
  static Attribute Float(const std::string& name, double v) { Attribute a; a.name = name; a.kind = AttrKind::Float; a.f = static_cast<float>(v); return a; }
  static Attribute Floats(const std::string& name, std::vector<double> v) { Attribute a; a.name = name; a.kind = AttrKind::Floats; a.floats = std::move(v); for (double& x : a.floats) x = static_cast<float>(x); return a; }
  static Attribute Tensor(const std::string& name, Array v) { Attribute a; a.name = name; a.kind = AttrKind::Tensor; a.t = std::move(v); return a; }
};

// A dimension of a value: its exact size, an onnxsim::SymExpr (nfcuop_sym_expr.hpp), which is an integer (at least 1) or a polynomial
// in symbols: a symbol is ONNX's dim_param (e.g. "N"), and products and sums of symbols are polynomials ("4*N", "N+1"). The size of a
// symbol is given when the graph is evaluated (Graph::bind), and with it the size of every polynomial of it. Two dimensions are equal
// when they are the same polynomial (N against N is N, and N*4 is 4*N); N against 1 broadcasts to N, and any other combination of
// dimensions that are not equal is an Error (the operators say which combinations they accept). Inputs have integer or symbol
// dimensions only: a polynomial is derived by an operator (Reshape's -1, Concat, Pad), and ONNX cannot name it when it is exported.
struct Dim {
  onnxsim::SymExpr expr;  // the exact size; without a symbol when the dimension is an integer
  Dim() : expr(1) {}
  Dim(int64_t n) : expr(n) {}
  explicit Dim(onnxsim::SymExpr e) : expr(std::move(e)) {}
  static Dim symbol(const std::string& s) { return Dim(onnxsim::SymExpr::Symbol(s)); }
  bool is_symbol() const { return expr.is_symbolic(); }  // not an integer: a symbol or a polynomial in symbols
  int64_t size() const;                                   // the size of an integer dimension; Error for a symbolic one
  std::string str() const { return expr.str(); }          // "4", "N", "4*N"
  bool operator==(const Dim& o) const { return expr.terms() == o.expr.terms(); }
  bool operator!=(const Dim& o) const { return !(*this == o); }
  friend Dim operator+(const Dim& a, const Dim& b) { return Dim(a.expr + b.expr); }
  friend Dim operator*(const Dim& a, const Dim& b) { return Dim(a.expr * b.expr); }
};
using Dims = std::vector<Dim>;
// The size each symbol takes at evaluation time (every symbol of the graph, each at least 1).
using Bindings = std::map<std::string, int64_t>;

struct Value {
  std::string name;  // unique in the graph; the name in the ONNX file
  DType dtype;
  Shape shape;       // the size of every dimension that is an integer; 0 where it is symbolic
  // Where some dimension is symbolic (both empty when the value is static): the symbol of every dimension that is exactly one symbol
  // ("" for an integer or a polynomial), and the exact size of every dimension.
  std::vector<std::string> syms;
  Dims exprs;
};

struct Node {
  std::string op;
  std::string name;
  std::vector<int> inputs;  // value ids; -1 is an omitted optional input
  int output = -1;          // the first output: every ONNX operator supported here has one
  std::vector<int> outputs; // all of them, with consecutive ids; only a custom operator has several
  std::string domain;       // "" for ONNX's own operators, else a custom operator's (register_custom_op)
  std::vector<Attribute> attrs;
  const Attribute* attr(const std::string& n) const;
  int64_t attr_int(const std::string& n, int64_t dflt) const;
  double attr_float(const std::string& n, double dflt) const;        // the value of a FLOAT attribute (float32 precision)
  std::vector<int64_t> attr_ints(const std::string& n) const;        // the INTS attribute, or {} when absent
  bool has_attr(const std::string& n) const { return attr(n) != nullptr; }
};

using nfcuop::to_string;  // the Shape overload stays visible in hir
std::string to_string(const Dims& d);  // "[N,4]": a symbol by its name

// ONNX TensorProto.DataType of a dtype (FLOAT 1, INT8 3, INT32 6, INT64 7, BOOL 9, DOUBLE 11).
int onnx_dtype(DType d);
// Whether `op` is an operator of the ONNX standard (the operators the hir names with ONNX's names). False for the operators with no
// ONNX counterpart: Log2 Log10 Expm1 Log1p Atan2 BitwiseLeftShift BitwiseRightShift. The reader refuses them, to_onnx refuses them.
bool is_onnx_operator(const std::string& op);
// Whether `op` is one of the com.microsoft quantized operators that hir has as its own (a node of it has no domain here; the reader and
// to_onnx put it in com.microsoft): QLinearAdd QLinearAveragePool QLinearGlobalAveragePool QGemm QLinearSoftmax.
bool is_contrib_operator(const std::string& op);

// ---- custom operators ----
// An operator of a domain of its own: what its outputs are, and what they contain. The lowering to UOps does not know it, so a graph
// with one runs in steps (nfcuop_custom.hpp, and nfcuop_cuda_graph.hpp on a GPU), with everything else fused as before.
struct TensorType {
  DType dtype = DType::Float32;
  Dims shape;
};
struct CustomOp {
  // The type of each output (at least one); throws Error for inputs or attributes it does not take.
  std::function<std::vector<TensorType>(const Node&, const std::vector<TensorType>&)> infer;
  // The reference: the outputs for these inputs. May be empty: the graph then only runs where the operator has a kernel.
  std::function<std::vector<Array>(const Node&, const std::vector<Array>&)> eval;
  // (output, input): the output takes the input's buffer, as an optimizer's step updates its state. The two have one type. The
  // graph's meaning does not change: whoever runs it copies the input first when something else still reads it.
  // Empty: none.
  std::function<std::vector<std::pair<int, int>>(const Node&)> in_place;
};
// Registers an operator for the process, or replaces it. `domain` is not empty and not "ai.onnx".
void register_custom_op(const std::string& domain, const std::string& op, CustomOp impl);
const CustomOp* find_custom_op(const std::string& domain, const std::string& op);   // nullptr when there is none

class Graph {
 public:
  // An input to be fed when the graph runs. Names must be unique among all values.
  int add_input(const std::string& name, DType d, const Shape& shape) { return add_symbolic_input(name, d, to_dims(shape)); }
  // An input whose dimensions may be symbols (ONNX dim_param); the same as add_input when none is.
  int add_symbolic_input(const std::string& name, DType d, const Dims& shape);
  static Dims to_dims(const Shape& s) { return Dims(s.begin(), s.end()); }
  // A constant tensor; name "" picks one.
  int add_initializer(const std::string& name, const Array& a);
  // Appends a node, infers its output (throws Error for an unknown operator, a bad input, dtype or attribute) and
  // returns the id of the output value. Operator inputs that ONNX wants as constants (Reshape's shape, axes, Slice
  // bounds, ...) must be initializers.
  // `out_name` names the output value in the ONNX file; "" picks one.
  int add_node(const std::string& op, std::vector<int> inputs, std::vector<Attribute> attrs = {}, const std::string& out_name = "");

  // Appends a node of a registered custom operator and returns the ids of its outputs. `out_names` may be shorter than the outputs.
  std::vector<int> add_custom_node(const std::string& domain, const std::string& op, std::vector<int> inputs, std::vector<Attribute> attrs = {},
                                   const std::vector<std::string>& out_names = {}, const std::string& node_name = "");

  // The reader for to_onnx's format: parses a ModelProto (any producer; IR version 3+, default-domain opset 13+, or 11 for the operators that mean the same there; auto_pad becomes pads; nodes, initializers
  // in raw_data or the typed fields, Constant nodes, int/ints/float/floats/string/tensor attributes, static shapes) and adds its
  // values to this graph. Values whose names already exist here (inputs, initializers, node outputs) are the existing values
  // (dtype and shape must agree, else Error), a node whose output exists is skipped, everything else is appended: this is how a
  // model computed from a sub-graph of this graph (the gradient models of nfcuop_onnxgrad.hpp) is merged back. Constant nodes
  // become initializers; an input that has an initializer of the same name is the initializer. Returns the ids of the model's
  // graph outputs in order. Throws Error for what hir does not support (unknown operator, dtype, dynamic shape, several
  // outputs). A node of another domain needs its operator registered (register_custom_op).
  std::vector<int> merge_onnx(const std::string& model_bytes);
  // A new graph with the model's content; `outputs` receives the ids of its graph outputs.
  static Graph from_onnx(const std::string& model_bytes, std::vector<int>* outputs = nullptr);
  int find_value(const std::string& name) const;  // the id of the value of this name, or -1
  Dims dims(int id) const;                  // the shape of a value, with its symbols
  bool symbolic(int id) const { return !value(id).syms.empty(); }  // whether a dimension of the value is a symbol
  std::vector<std::string> symbols() const;  // the symbols of the graph's inputs, sorted, without repetitions
  // A copy of the graph with every symbol bound to its size: the inputs get the bound shapes and every operator is inferred again
  // with them (so a Reshape that copied a symbol gets its integer). Value ids are the same in both graphs. Throws Error when a
  // symbol has no binding, when a binding names no symbol of the graph or is below 1, or when an operator cannot take the sizes.
  Graph bind(const Bindings& b) const;
  // A copy of the graph, with the same value ids, where each node is what `f` returns for it: another operator, inputs or attributes
  // (value ids of this graph, all before the node). It must have the same number of outputs; their types are inferred again.
  Graph with_nodes(const std::function<Node(const Node&)>& f) const;

  size_t num_values() const { return values_.size(); }
  const Value& value(int id) const;
  const std::vector<Node>& nodes() const { return nodes_; }
  const std::vector<int>& inputs() const { return inputs_; }
  const Array* initializer(int id) const;  // nullptr unless `id` is an initializer
  int producer(int id) const;              // index into nodes(), or -1 for inputs and initializers
  std::vector<int64_t> const_ints(int id) const;  // an int32 or int64 initializer's values; throws Error otherwise

  // The ModelProto (ONNX IR version 8, opset 18, domain ""; version 1 of each custom operator's domain) that computes `outputs` from the graph's inputs, as bytes.
  // Only what the outputs depend on is written. An output that is an input or an initializer needs an Identity first
  // (the numpy API adds one). `outputs` must be distinct values.
  std::string to_onnx(const std::vector<int>& outputs, const std::string& graph_name = "nfcuop") const;
  std::string str() const;  // one line per node: `%v5 = MatMul(%v1, %v2) : float32[2,4]`

 private:
  int new_value(const std::string& name, DType d, const Dims& shape);
  Graph rebuilt(const Bindings* b, const std::function<Node(const Node&)>* f) const;
  void append(Node n, const std::string& node_name);   // names the node; its outputs are values already
  int add_node_named(const std::string& op, std::vector<int> inputs, std::vector<Attribute> attrs, const std::string& out_name, const std::string& node_name);
  std::deque<Value> values_;  // stable addresses: Tensor::shape() hands out references
  std::vector<Node> nodes_;
  std::vector<int> inputs_;
  std::vector<int> producer_;
  std::map<int, Array> inits_;
  std::map<std::string, int> names_;
  std::map<std::string, int> node_names_;  // node names are unique too (ONNX tools want that)
};

// Lowers values of a hir::Graph to tensors of a ut::Session (memoized), so they can be evaluated with the UOp
// interpreter or rendered. Inputs become placeholders named like the inputs, initializers become buffers. The graph
// may grow between calls. A value with a symbolic dimension cannot be lowered: bind the graph first (Graph::bind).
class Lowerer {
 public:
  // The values `as_inputs` are placeholders of their names, as inputs are, whatever produces them. The outputs of a custom operator
  // must be among them.
  Lowerer(const Graph& g, ut::Session& s, std::set<int> as_inputs = {}) : g_(g), s_(s), as_inputs_(std::move(as_inputs)) {}
  // Iterative (no recursion on the depth of the graph: a chain of thousands of nodes is fine).
  ut::Tensor get(int value);

 private:
  ut::Tensor lower_one(int value);  // its inputs are in memo_ already
  const Graph& g_;
  ut::Session& s_;
  std::map<int, ut::Tensor> memo_;
  std::set<int> as_inputs_;
};

// Evaluates values of a graph whose inputs may have symbolic dimensions. For each binding of the symbols the graph is bound
// (Graph::bind), lowered and evaluated by the UOp interpreter; the lowering is cached per binding, keyed on the bindings in
// symbol-name order, so the same sizes again cost nothing to lower. The graph must outlive the Evaluator and must not change
// while it is in use (values added later are fine if they are not evaluated from an earlier binding).
class Evaluator {
 public:
  explicit Evaluator(const Graph& g) : g_(g) {}
  // The values of `outputs` (value ids of the graph) for the feeds (input name -> Array of the bound shape and dtype).
  std::vector<Array> eval(const Bindings& b, const std::vector<int>& outputs, const std::map<std::string, Array>& feeds = {});
  size_t bindings_lowered() const { return cache_.size(); }  // the number of distinct bindings lowered so far

 private:
  struct Entry {
    explicit Entry(Graph g) : bound(std::move(g)), low(bound, s) {}
    Graph bound;
    ut::Session s;
    Lowerer low;
  };
  const Graph& g_;
  std::map<std::string, std::unique_ptr<Entry>> cache_;
};

}  // namespace hir
}  // namespace nfcuop
