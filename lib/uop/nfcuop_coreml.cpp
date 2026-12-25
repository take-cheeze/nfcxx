// nfcuop Core ML back end (nfcuop_coreml.hpp): the renderer to an ML Program, written as protobuf by hand (the messages of
// coremltools' Model.proto, FeatureTypes.proto and MIL.proto), and the runtime over CoreML.framework (nfcuop_objc.hpp).
#include "nfcuop_coreml.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>
#include <unordered_map>

#include "nfcuop_objc.hpp"
#include "nfcuop_raw.hpp"

namespace nfcuop {
namespace {

// ---- protobuf ----

struct Pb {
  std::string b;
  void varint(uint64_t v) {
    while (v >= 0x80) { b += static_cast<char>(v | 0x80); v >>= 7; }
    b += static_cast<char>(v);
  }
  Pb& i(int field, int64_t v) { varint(static_cast<uint64_t>(field) << 3); varint(static_cast<uint64_t>(v)); return *this; }
  Pb& s(int field, const std::string& v) { varint(static_cast<uint64_t>(field) << 3 | 2); varint(v.size()); b += v; return *this; }
  Pb& m(int field, const Pb& v) { return s(field, v.b); }
  Pb& entry(int field, const std::string& key, const Pb& value) { return m(field, Pb().s(1, key).m(2, value)); }   // of a map<string, message>
};

enum MilType { kBool = 1, kString = 2, kF16 = 10, kF32 = 11, kI32 = 23 };   // MILSpec.DataType

const char* mil_name(MilType t) {
  switch (t) {
    case kBool: return "bool";
    case kString: return "string";
    case kF16: return "fp16";
    case kF32: return "fp32";
    case kI32: return "int32";
  }
  return "?";
}

Pb tensor_type(MilType t, const Shape& shape) {   // a ValueType
  Pb tt;
  tt.i(1, t).i(2, static_cast<int64_t>(shape.size()));
  for (int64_t d : shape) tt.m(3, Pb().m(1, Pb().i(1, d)));
  return Pb().m(1, tt);
}

template <typename T>
std::string packed(const std::vector<T>& v) {
  return std::string(reinterpret_cast<const char*>(v.data()), v.size() * sizeof(T));
}

const char* const kWeights = "@model_path/weights/weight.bin";

Shape ms(const Shape& s) { return s.empty() ? Shape{1} : s; }   // Core ML's arrays have a dimension

// A value or an argument in both forms of a program: the message of the package, and MIL's text as Core ML's compiler prints it.
struct Lit {
  Pb pb;
  std::string s;
};

std::string mil_type(MilType t, const Shape& shape) { return std::string("tensor<") + mil_name(t) + ", " + to_string(shape) + ">"; }

std::string mil_number(MilType t, double v) {
  if (t == kBool) return v != 0 ? "true" : "false";
  if (t == kI32) return std::to_string(static_cast<int64_t>(v));
  if (t == kF16) v = float_of_half(half_of(static_cast<float>(v)));
  else v = static_cast<float>(v);
  if (std::isnan(v)) return "nan";
  if (std::isinf(v)) return v < 0 ? "-inf" : "inf";
  char b[40];
  std::snprintf(b, sizeof b, "%a", v);
  return b;
}

// Row-major elements in brackets, nested as the shape is: "[[1, 2], [3, 4]]"; a scalar's by itself.
std::string mil_elements(const Shape& shape, const std::vector<std::string>& e) {
  if (shape.empty()) return e.at(0);
  std::string s;
  for (size_t k = 0; k < e.size(); k++) {
    int64_t block = 1, opens = 0;
    for (size_t d = shape.size(); d-- > 0;) {
      block *= shape[d];
      if (static_cast<int64_t>(k) % block == 0) opens++;
    }
    if (k) s += std::string(static_cast<size_t>(opens), ']') + ", ";
    s += std::string(static_cast<size_t>(opens), '[') + e[k];
  }
  return s + std::string(shape.size(), ']');
}

class Renderer {
 public:
  explicit Renderer(const CoreMLOptions& o) : opt_(o), fl_(o.fp16 ? kF16 : kF32) {}

  CoreMLProgram run(const std::vector<const UOp*>& roots) {
    if (roots.empty()) throw Error("render_coreml: no outputs");
    std::map<std::string, const UOp*> vars;
    std::set<const UOp*> seen;
    for (const UOp* r : roots)
      for (const UOp* u : toposort(r)) {
        if (!seen.insert(u).second) continue;
        mil(u);
        if (u->op != Op::Var) continue;
        auto [it, fresh] = vars.insert({u->name, u});
        if (!fresh && it->second != u) throw Error("render_coreml: two variables named " + u->name + " differ in dtype or shape");
      }
    for (const auto& kv : opt_.weights)
      if (!vars.count(kv.first)) throw Error("render_coreml: no variable for the weights " + kv.first);
    Pb desc, fn;
    std::string params, results;
    for (const auto& [name, u] : vars) {
      if (opt_.weights.count(name)) { weight(u, opt_.weights.at(name)); continue; }
      const std::string f = "in" + std::to_string(prog_.inputs.size());
      const Shape s = ms(u->shape);
      if (s.size() > 5) refuse(u, "an input of more than 5 dimensions");
      const MilType t = u->dtype == DType::Float32 ? kF32 : kI32;   // features are Float32 or Int32 (a Bool is an Int32)
      desc.m(1, feature(f, s, t));
      fn.m(1, Pb().s(1, f).m(2, tensor_type(t, s)));
      params += (params.empty() ? "" : ", ") + mil_type(t, s) + " " + f;
      prog_.inputs.push_back(CInput{name, u->dtype, u->shape, {}, {}});
      vals_[u] = convert(Val{f, s, t}, mil(u));
    }
    if (prog_.inputs.empty()) throw Error("render_coreml: a Core ML model needs an input");
    Pb block;
    std::vector<std::string> outs;
    for (const UOp* r : roots) {
      const std::string f = "out" + std::to_string(outs.size());
      Val v = full(value(r), ms(r->shape));
      const MilType t = r->dtype == DType::Float32 ? kF32 : kI32;
      if (v.t != t) op("cast", {{"x", ref(v)}, {"dtype", text(mil_name(t))}}, v.shape, t, f);
      else op("identity", {{"x", ref(v)}}, v.shape, t, f);
      desc.m(10, feature(f, v.shape, t));
      outs.push_back(f);
      prog_.outputs.push_back(COutput{r->dtype, r->shape, {}, {}});
    }
    for (const std::string& f : outs) {
      block.s(2, f);
      results += (results.empty() ? "" : ", ") + f;
    }
    prog_.text = "program(1.0)\n{\n    func main<ios16>(" + params + ") {\n" + prog_.text + "    } -> (" + results + ");\n}\n";   // CoreML6 is ios16
    block.b += ops_.b;
    const char* opset = "CoreML6";   // specification version 7: macOS 13
    fn.s(2, opset).entry(3, opset, block);
    Pb program;
    program.i(1, 1).entry(2, "main", fn);
    prog_.model = Pb().i(1, 7).m(2, desc).m(502, program).b;
    if (blobs_) {
      const uint32_t head[2] = {blobs_, 2};   // the count and the version of the format
      std::memcpy(&weights_[0], head, sizeof head);
      prog_.weights = weights_;
    }
    return std::move(prog_);
  }

 private:
  // A node's tensor. `shape` is the tensor's own: where the node has a larger size, the tensor has size 1 and is broadcast (an
  // Expand costs nothing until something needs its elements).
  struct Val {
    std::string name;
    Shape shape;
    MilType t = kF16;
  };
  using Args = std::vector<std::pair<std::string, Lit>>;   // parameter -> Binding

  const CoreMLOptions& opt_;
  MilType fl_;
  CoreMLProgram prog_;
  Pb ops_;
  int next_ = 0;
  std::unordered_map<const UOp*, Val> vals_;
  std::unordered_map<const UOp*, bool> constant_;
  std::string weights_ = std::string(64, '\0');
  uint32_t blobs_ = 0;

  [[noreturn]] static void refuse(const UOp* u, const std::string& why) {
    throw Error("render_coreml: " + std::string(name(u->op)) + " " + name(u->dtype) + to_string(u->shape) + ": " + why);
  }

  MilType mil(const UOp* u) const {
    switch (u->dtype) {
      case DType::Float32: return fl_;
      case DType::Int32: return kI32;
      case DType::Bool: return kBool;
      default: refuse(u, "Float32, Int32 and Bool are rendered");
    }
  }

  static Pb feature(const std::string& name, const Shape& s, MilType t) {   // a FeatureDescription of a multi-array
    std::string dims;
    for (int64_t d : s) { Pb v; v.varint(static_cast<uint64_t>(d)); dims += v.b; }
    return Pb().s(1, name).m(3, Pb().m(5, Pb().s(1, dims).i(2, t == kF32 ? 65568 : 131104)));
  }

  // ---- values of parameters ----
  // `elements`: in the text, "[1, 2]" for a tensor and "1" for a scalar
  static Lit immediate(MilType t, const Shape& shape, const Pb& tensor, const std::string& elements) {
    return {Pb().m(2, tensor_type(t, shape)).m(3, Pb().m(1, tensor)), mil_type(t, shape) + "(" + elements + ")"};
  }
  static Lit bound(const Lit& value) { return {Pb().m(2, value.pb), value.s}; }
  static Lit ref(const Val& v) { return {Pb().s(1, v.name), v.name}; }
  static Lit string(const std::string& s) { return immediate(kString, {}, Pb().m(4, Pb().s(1, s)), "\"" + s + "\""); }
  static Lit text(const std::string& s) { return bound(string(s)); }
  static Lit flag(bool b) { return bound(immediate(kBool, {}, Pb().m(3, Pb().s(1, std::string(1, b ? 1 : 0))), b ? "true" : "false")); }
  static Lit ints(const Shape& v) {
    Pb d;
    for (int64_t x : v) d.varint(static_cast<uint64_t>(x));
    return bound(immediate(kI32, {static_cast<int64_t>(v.size())}, Pb().m(2, Pb().s(1, d.b)), to_string(v)));
  }
  static Lit number(MilType t, const Shape& shape, double v) {   // every element v
    const size_t n = static_cast<size_t>(numel(shape));
    const std::string e = mil_elements(shape, std::vector<std::string>(n, mil_number(t, v)));
    if (t == kF16) return immediate(t, shape, Pb().m(7, Pb().s(1, packed(std::vector<uint16_t>(n, half_of(static_cast<float>(v)))))), e);
    if (t == kF32) return immediate(t, shape, Pb().m(1, Pb().s(1, packed(std::vector<float>(n, static_cast<float>(v))))), e);
    if (t == kBool) return immediate(t, shape, Pb().m(3, Pb().s(1, std::string(n, v != 0 ? 1 : 0))), e);
    Pb d;
    for (size_t k = 0; k < n; k++) d.varint(static_cast<uint64_t>(static_cast<int64_t>(v)));
    return immediate(t, shape, Pb().m(2, Pb().s(1, d.b)), e);
  }

  // ---- operations ----
  Val op(const std::string& type, const Args& args, const Shape& shape, MilType t, std::string out = "", const Lit* val = nullptr) {
    if (shape.size() > 5) throw Error("render_coreml: " + type + " of " + to_string(shape) + ": Core ML's operations take at most 5 dimensions");
    if (out.empty()) out = "v" + std::to_string(next_++);
    Pb o;
    o.s(1, type);
    std::string params;
    for (const auto& a : args) {
      o.entry(2, a.first, Pb().m(1, a.second.pb));
      params += (params.empty() ? "" : ", ") + a.first + " = " + a.second.s;
    }
    o.m(3, Pb().s(1, out).m(2, tensor_type(t, shape)));
    o.entry(5, "name", string(out).pb);
    if (val) o.entry(5, "val", val->pb);
    ops_.m(3, o);
    prog_.operations++;
    prog_.text += "        " + mil_type(t, shape) + " " + out + " = " + type + "(" + params + ")[name = " + string(out).s + (val ? ", val = " + val->s : "") + "];\n";
    return Val{out, shape, t};
  }
  Val constant(MilType t, const Shape& shape, double v) {
    const Lit val = number(t, shape, v);
    return op("const", {}, shape, t, "", &val);
  }
  Val convert(const Val& v, MilType t) { return v.t == t ? v : op("cast", {{"x", ref(v)}, {"dtype", text(mil_name(t))}}, v.shape, t); }
  Val reshape(const Val& v, const Shape& s) { return v.shape == s ? v : op("reshape", {{"x", ref(v)}, {"shape", ints(s)}}, s, v.t); }
  Val transpose(const Val& v, const Shape& perm) {
    Shape s;
    bool same = true;
    for (size_t k = 0; k < perm.size(); k++) { s.push_back(v.shape[static_cast<size_t>(perm[k])]); same &= perm[k] == static_cast<int64_t>(k); }
    return same ? v : op("transpose", {{"x", ref(v)}, {"perm", ints(perm)}}, s, v.t);
  }
  // v with its broadcast axes written out up to `s`
  Val full(const Val& v, const Shape& s) {
    if (v.shape == s) return v;
    Shape reps;
    for (size_t k = 0; k < s.size(); k++) reps.push_back(s[k] / v.shape[k]);
    return op("tile", {{"x", ref(v)}, {"reps", ints(reps)}}, s, v.t);
  }
  Val binary(const std::string& type, const Val& a, const Val& b, MilType t) {
    Shape s = a.shape;
    for (size_t k = 0; k < s.size(); k++) s[k] = std::max(s[k], b.shape[k]);
    return op(type, {{"x", ref(a)}, {"y", ref(b)}}, s, t);
  }
  Val unary(const std::string& type, const Val& a) { return op(type, {{"x", ref(a)}}, a.shape, a.t); }
  Val times(const Val& a, double c) { return binary("mul", a, constant(a.t, Shape(a.shape.size(), 1), c), a.t); }

  void weight(const UOp* u, const Array& a) {
    if (a.dtype != u->dtype || a.shape != u->shape)
      refuse(u, "the weights " + u->name + " are " + name(a.dtype) + to_string(a.shape));
    const MilType t = mil(u);
    const Shape s = ms(u->shape);
    const size_t n = a.data.size();
    Lit val;
    if (t == kF16 || t == kF32) {   // a blob: 64 bytes that describe it, then its data, both at multiples of 64
      std::string data;
      if (t == kF16) {
        std::vector<uint16_t> h(n);
        for (size_t k = 0; k < n; k++) h[k] = half_of(static_cast<float>(a.data[k].f));
        data = packed(h);
      } else {
        std::vector<float> h(n);
        for (size_t k = 0; k < n; k++) h[k] = static_cast<float>(a.data[k].f);
        data = packed(h);
      }
      const uint64_t at = weights_.size();
      struct { uint32_t sentinel, type; uint64_t bytes, offset, reserved[5]; } meta = {0xDEADBEEFu, t == kF16 ? 1u : 2u, data.size(), at + 64, {}};
      weights_.append(reinterpret_cast<const char*>(&meta), 64);
      weights_ += data;
      weights_.resize((weights_.size() + 63) / 64 * 64, '\0');
      blobs_++;
      val.pb.m(2, tensor_type(t, s)).m(5, Pb().s(1, kWeights).i(2, static_cast<int64_t>(at)));
      val.s = mil_type(t, s) + "(BLOBFILE(path = " + string(kWeights).s + ", offset = tensor<uint64, []>(" + std::to_string(at) + ")))";
    } else {
      Pb d;
      std::vector<std::string> e;
      for (size_t k = 0; k < n; k++) {
        d.varint(static_cast<uint64_t>(a.data[k].i));
        e.push_back(mil_number(t, static_cast<double>(a.data[k].i)));
      }
      val = immediate(t, s, Pb().m(t == kBool ? 3 : 2, Pb().s(1, d.b)), mil_elements(s, e));
    }
    vals_[u] = op("const", {}, s, t, "", &val);
  }

  // Whether a node's value is known when the model compiles: it reads no input.
  bool is_constant(const UOp* u) {
    const auto it = constant_.find(u);
    if (it != constant_.end()) return it->second;
    bool c = u->op != Op::Var || opt_.weights.count(u->name) != 0;
    for (const UOp* s : u->src) c = c && is_constant(s);
    return constant_[u] = c;
  }

  // ---- nodes ----
  const Val& value(const UOp* u) {
    const auto it = vals_.find(u);
    if (it != vals_.end()) return it->second;
    const Val v = render(u);
    return vals_[u] = v;
  }

  Val render(const UOp* u) {
    const MilType t = mil(u);
    if (u->is_const()) return constant(t, Shape(ms(u->shape).size(), 1), is_float(u->dtype) ? u->value.f : static_cast<double>(u->value.i));
    if (is_reduce(u->op)) return reduce(u);
    if (is_movement(u->op)) return movement(u);
    const DType in = u->src[0]->dtype;
    const bool fl = in == DType::Float32, b = in == DType::Bool;
    auto X = [&](size_t k) { return value(u->src[k]); };
    auto two = [&](const char* type) { const Val x = X(0), y = X(1); return binary(type, x, y, t); };
    auto one = [&](const char* type) { return unary(type, X(0)); };
    switch (u->op) {
      case Op::Neg: return times(X(0), -1);
      case Op::Sqrt: return one("sqrt");
      case Op::Exp2: return one("exp2");
      case Op::Sin: return one("sin");
      case Op::Acos: return one("acos");
      case Op::Asin: return one("asin");
      case Op::Atan: return one("atan");
      case Op::Atanh: return one("atanh");
      case Op::Cosh: return one("cosh");
      case Op::Sinh: return one("sinh");
      case Op::Tan: return one("tan");
      case Op::Round: return one("round");
      case Op::Log2: case Op::Log10: {
        const Val x = X(0);
        const Val l = op("log", {{"x", ref(x)}, {"epsilon", bound(number(t, {}, 0))}}, x.shape, t);
        return times(l, u->op == Op::Log2 ? 1.4426950408889634 : 0.43429448190325182);
      }
      case Op::Add: return two("add");
      case Op::Sub: return two("sub");
      case Op::Mul: return two("mul");
      case Op::FDiv: return two("real_div");
      case Op::Max: return two(b ? "logical_or" : "maximum");
      case Op::CmpLt:
        if (b) { const Val x = unary("logical_not", X(0)), y = X(1); return binary("logical_and", x, y, t); }
        {
          // The ANE compiler (macOS 26) computes less(c, y) with a constant c as less(y, c): the constant goes second.
          const Val x = X(0), y = X(1);
          return is_constant(u->src[0]) ? binary("greater", y, x, t) : binary("less", x, y, t);
        }
      case Op::CmpNe: return two(b ? "logical_xor" : "not_equal");
      case Op::And: if (b) return two("logical_and"); break;
      case Op::Or: if (b) return two("logical_or"); break;
      case Op::Xor: if (b) return two("logical_xor"); break;
      case Op::Where: {
        const Val c = X(0), x = X(1), y = X(2);
        Shape s = c.shape;
        for (size_t k = 0; k < s.size(); k++) s[k] = std::max({s[k], x.shape[k], y.shape[k]});
        return op("select", {{"cond", ref(full(c, s))}, {"a", ref(full(x, s))}, {"b", ref(full(y, s))}}, s, t);
      }
      case Op::Cast:
        if (u->dtype == DType::Bool && !b) {   // != 0: a NaN is true
          const Val x = X(0);
          return binary("not_equal", x, constant(x.t, Shape(x.shape.size(), 1), 0), t);
        }
        return convert(X(0), t);
      default: break;
    }
    refuse(u, std::string("not rendered") + (fl ? "" : " for integers"));
  }

  Val movement(const UOp* u) {
    const UOp* x = u->src[0];
    Val v = value(x);
    const Shape xs = ms(x->shape), us = ms(u->shape);
    const size_t r = us.size();
    switch (u->op) {
      case Op::Expand: return v;
      case Op::Permute: return transpose(v, u->arg);
      case Op::Reshape: {
        // dimensions of 1 that come or go leave the others, broadcast or not, as they are
        std::vector<size_t> a, b;
        for (size_t k = 0; k < xs.size(); k++) if (xs[k] > 1) a.push_back(k);
        for (size_t k = 0; k < r; k++) if (us[k] > 1) b.push_back(k);
        bool same = a.size() == b.size();
        for (size_t k = 0; same && k < a.size(); k++) same = xs[a[k]] == us[b[k]];
        if (numel(v.shape) == 1) return reshape(v, Shape(r, 1));
        if (!same) return reshape(full(v, xs), us);
        Shape s(r, 1);
        for (size_t k = 0; k < a.size(); k++) s[b[k]] = v.shape[a[k]];
        return reshape(v, s);
      }
      case Op::Shrink: {
        Shape begin, size;
        bool all = true;
        for (size_t k = 0; k < r; k++) {
          const bool one = v.shape[k] == 1;   // broadcast along k: any part of it is the same
          begin.push_back(one ? 0 : u->arg[k]);
          size.push_back(one ? 1 : us[k]);
          all &= size[k] == v.shape[k];
        }
        return all ? v : op("slice_by_size", {{"x", ref(v)}, {"begin", ints(begin)}, {"size", ints(size)}}, size, v.t);
      }
      case Op::Flip: {
        Shape axes;
        for (int64_t a : u->arg) if (v.shape[static_cast<size_t>(a)] > 1) axes.push_back(a);
        return axes.empty() ? v : op("reverse", {{"x", ref(v)}, {"axes", ints(axes)}}, v.shape, v.t);
      }
      case Op::Pad: {
        Shape s = v.shape, pad;
        for (size_t k = 0; k < r; k++) {
          pad.push_back(u->arg[k]);
          pad.push_back(u->arg[r + k]);
          if (u->arg[k] || u->arg[r + k]) s[k] = xs[k];
        }
        v = full(v, s);
        for (size_t k = 0; k < r; k++) s[k] += pad[2 * k] + pad[2 * k + 1];
        if (v.t == kBool) v = convert(v, kI32);
        v = op("pad", {{"x", ref(v)}, {"pad", ints(pad)}, {"mode", text("constant")}, {"constant_val", bound(number(v.t, {}, 0))}}, s, v.t);
        return convert(v, mil(u));
      }
      default: refuse(u, "not a movement op");
    }
  }

  Val reduce(const UOp* u) {
    const UOp* x = u->src[0];
    if (u->dtype == DType::Bool) refuse(u, "a Bool reduction is not rendered");
    if (u->op == Op::ReduceSum && x->op == Op::Mul && u->dtype == DType::Float32) {
      Val v;
      if (matmul(u, x, &v)) return v;
    }
    Val v = value(x);
    const Shape xs = ms(x->shape);
    Shape axes, s = v.shape;
    double copies = 1;   // a sum along a broadcast axis is a product
    for (int64_t a : u->arg) {
      const size_t k = static_cast<size_t>(a);
      if (v.shape[k] > 1) axes.push_back(a);
      else copies *= static_cast<double>(xs[k]);
      s[k] = 1;
    }
    if (!axes.empty()) v = op(u->op == Op::ReduceSum ? "reduce_sum" : "reduce_max", {{"x", ref(v)}, {"axes", ints(axes)}, {"keep_dims", flag(true)}}, s, v.t);
    return u->op == Op::ReduceSum && copies > 1 ? times(v, copies) : v;
  }

  // The sum of x * y as a matmul. An axis both operands have is summed (K) or a batch axis; one that only x has is a row axis (M),
  // one that only y has a column axis (N); one that neither has stays broadcast. x becomes [B, M, K], y [B, K, N].
  bool matmul(const UOp* u, const UOp* mul, Val* out) {
    const Val x = value(mul->src[0]), y = value(mul->src[1]);
    const Shape s = ms(mul->shape);
    const std::set<int64_t> sum(u->arg.begin(), u->arg.end());
    Shape B, M, N, K;
    for (size_t k = 0; k < s.size(); k++) {
      const bool inx = x.shape[k] > 1, iny = y.shape[k] > 1, red = sum.count(static_cast<int64_t>(k)) != 0;
      if (s[k] == 1 || (!inx && !iny && !red)) continue;
      if (red && !(inx && iny)) return false;
      (red ? K : inx && iny ? B : inx ? M : N).push_back(static_cast<int64_t>(k));
    }
    if (K.empty() || (M.empty() && N.empty())) return false;
    auto size = [&](const Shape& axes) { int64_t n = 1; for (int64_t a : axes) n *= s[static_cast<size_t>(a)]; return n; };
    auto operand = [&](const Val& v, const Shape& p, const Shape& q) {   // [B, p, q]
      Shape perm = B, rest;
      perm.insert(perm.end(), p.begin(), p.end());
      perm.insert(perm.end(), q.begin(), q.end());
      for (size_t k = 0; k < s.size(); k++)
        if (std::find(perm.begin(), perm.end(), static_cast<int64_t>(k)) == perm.end()) rest.push_back(static_cast<int64_t>(k));
      perm.insert(perm.end(), rest.begin(), rest.end());
      Shape to{size(p), size(q)};
      if (!B.empty()) to.insert(to.begin(), size(B));
      return reshape(transpose(v, perm), to);
    };
    const Val a = operand(x, M, K), b = operand(y, K, N);
    Shape zs{size(M), size(N)};
    if (!B.empty()) zs.insert(zs.begin(), size(B));
    Val z = op("matmul", {{"x", ref(a)}, {"y", ref(b)}, {"transpose_x", flag(false)}, {"transpose_y", flag(false)}}, zs, a.t);
    prog_.matmuls++;
    // back to the axes of u: those of B, M and N in that order, then the ones of size 1, then permuted
    Shape order = B, mid;
    order.insert(order.end(), M.begin(), M.end());
    order.insert(order.end(), N.begin(), N.end());
    for (int64_t k : order) mid.push_back(s[static_cast<size_t>(k)]);
    for (size_t k = 0; k < s.size(); k++)
      if (std::find(order.begin(), order.end(), static_cast<int64_t>(k)) == order.end()) { order.push_back(static_cast<int64_t>(k)); mid.push_back(1); }
    Shape inverse(s.size());
    for (size_t k = 0; k < order.size(); k++) inverse[static_cast<size_t>(order[k])] = static_cast<int64_t>(k);
    *out = transpose(reshape(z, mid), inverse);
    return true;
  }
};

}  // namespace

CoreMLProgram render_coreml(const std::vector<const UOp*>& roots, const CoreMLOptions& options) { return Renderer(options).run(roots); }

// ---- the runtime ----

namespace {

using objc::id;
using objc::send;

bool framework(std::string* why) {
  static const bool ok = objc::rt().ok && dlopen("/System/Library/Frameworks/CoreML.framework/CoreML", RTLD_NOW | RTLD_GLOBAL) && objc::cls("MLModel");
  if (!ok && why) *why = "Core ML is on macOS only";
  return ok;
}

id url_of(const std::string& path) { return send(objc::cls("NSURL"), "fileURLWithPath:", objc::str(path)); }
id shape_of(const Shape& s) {
  id a = send(objc::cls("NSMutableArray"), "array");
  for (int64_t d : s) send<void>(a, "addObject:", send(objc::cls("NSNumber"), "numberWithLong:", static_cast<long>(d)));
  return a;
}

// A completion handler (an Objective-C block) of two objects, as the compiler lays one out: `result` is retained, and wait() returns
// once it has been called.
struct Handler {
  struct Descriptor { unsigned long reserved, size; };
  struct Literal {
    void* isa;
    int flags, reserved;
    void (*invoke)(Literal*, id, id);
    const Descriptor* descriptor;
    Handler* self;
  } block;
  std::mutex m;
  std::condition_variable cv;
  bool done = false;
  id result = nullptr;
  std::string error;
  Handler() {
    static const Descriptor d = {0, sizeof(Literal)};
    // a global block: copying it is a no-op, so it stays in this object, which outlives the call
    block = {dlsym(RTLD_DEFAULT, "_NSConcreteGlobalBlock"), 1 << 28, 0,
             [](Literal* b, id r, id e) {
               std::lock_guard<std::mutex> l(b->self->m);
               b->self->result = objc::retain(r);
               if (!r) b->self->error = objc::error_text(e);
               b->self->done = true;
               b->self->cv.notify_one();
             },
             &d, this};
  }
  void wait() {
    std::unique_lock<std::mutex> l(m);
    cv.wait(l, [&] { return done; });
  }
};

std::string class_of(id o) { return o ? objc::text(send(send(o, "class"), "description")) : ""; }

}  // namespace

bool coreml_available(std::string* why, bool* ane) {
  if (ane) *ane = false;
  if (!framework(why)) return false;
  if (auto all = reinterpret_cast<id (*)()>(dlsym(RTLD_DEFAULT, "MLAllComputeDevices")); all && ane) {
    objc::Pool pool;
    id devs = all();
    for (unsigned long k = 0, n = send<unsigned long>(devs, "count"); k < n; k++)
      if (class_of(send(devs, "objectAtIndex:", k)) == "MLNeuralEngineComputeDevice") *ane = true;
  }
  return true;
}

struct CoreMLModule::Impl {
  std::string dir, compiled;   // the package's folder, and the model Core ML compiled from it
  id model = nullptr, config = nullptr, features = nullptr;
  ~Impl() {
    objc::release(features);
    objc::release(model);
    objc::release(config);
    objc::remove_tree(compiled);
    objc::remove_tree(dir);
  }
};

CoreMLModule::CoreMLModule() = default;
CoreMLModule::~CoreMLModule() = default;

std::shared_ptr<CoreMLModule> CoreMLModule::build(const CoreMLProgram& p, Units units) {
  std::string why;
  if (!framework(&why)) throw Error("CoreMLModule: " + why);
  objc::Pool pool;
  std::shared_ptr<CoreMLModule> m(new CoreMLModule());
  m->prog_ = p;
  m->impl_.reset(new Impl());
  Impl& I = *m->impl_;
  const char* tmp = std::getenv("TMPDIR");
  std::string dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/nfcuop-coreml-XXXXXX";
  if (!mkdtemp(&dir[0])) throw Error("CoreMLModule: cannot make a folder in " + dir);
  I.dir = dir;
  const std::string pkg = dir + "/model.mlpackage", data = pkg + "/Data/com.apple.CoreML";
  for (const std::string& d : {pkg, pkg + "/Data", data, data + "/weights"}) mkdir(d.c_str(), 0700);
  objc::write_file(data + "/model.mlmodel", p.model);
  std::string items = R"("6E666375-6F70-4000-8000-000000000001": {"author": "com.apple.CoreML", "description": "CoreML Model Specification", )"
                      R"("name": "model.mlmodel", "path": "com.apple.CoreML/model.mlmodel"})";
  if (!p.weights.empty()) {
    objc::write_file(data + "/weights/weight.bin", p.weights);
    items += R"(, "6E666375-6F70-4000-8000-000000000002": {"author": "com.apple.CoreML", "description": "CoreML Model Weights", )"
             R"("name": "weights", "path": "com.apple.CoreML/weights"})";
  }
  objc::write_file(pkg + "/Manifest.json", R"({"fileFormatVersion": "1.0.0", "itemInfoEntries": {)" + items +
                                         R"(}, "rootModelIdentifier": "6E666375-6F70-4000-8000-000000000001"})");
  id err = nullptr;
  id url = send(objc::cls("MLModel"), "compileModelAtURL:error:", url_of(pkg), &err);
  if (!url) throw Error("CoreMLModule: the model does not compile: " + objc::error_text(err) + "\n" + p.text);
  I.compiled = objc::text(send(url, "path"));
  I.config = send(send(objc::cls("MLModelConfiguration"), "alloc"), "init");
  send<void>(I.config, "setComputeUnits:", static_cast<long>(units));
  err = nullptr;
  I.model = objc::retain(send(objc::cls("MLModel"), "modelWithContentsOfURL:configuration:error:", url, I.config, &err));
  if (!I.model) throw Error("CoreMLModule: the model does not load: " + objc::error_text(err) + "\n" + p.text);
  return m;
}

namespace {

// Copies between row-major elements of 4 bytes and a multi-array, whose rows may be padded (its strides, in elements).
void copy_elements(id array, const Shape& shape, unsigned char* raw, bool to_array) {
  id st = send(array, "strides");
  unsigned char* base = send<unsigned char*>(array, "dataPointer");
  std::vector<int64_t> stride;
  for (size_t k = 0; k < shape.size(); k++) stride.push_back(send<long>(send(st, "objectAtIndex:", static_cast<unsigned long>(k)), "longValue"));
  const int64_t n = numel(shape);
  std::vector<int64_t> ix(shape.size(), 0);
  for (int64_t i = 0; i < n; i++) {
    int64_t at = 0;
    for (size_t k = 0; k < ix.size(); k++) at += ix[k] * stride[k];
    if (to_array) std::memcpy(base + 4 * at, raw + 4 * i, 4);
    else std::memcpy(raw + 4 * i, base + 4 * at, 4);
    for (size_t k = ix.size(); k-- > 0 && ++ix[k] == shape[k];) ix[k] = 0;
  }
}

id predict(id model, id features) {
  id err = nullptr;
  id out = send(model, "predictionFromFeatures:error:", features, &err);
  if (!out) throw Error("CoreMLModule: the prediction failed: " + objc::error_text(err));
  return out;
}

}  // namespace

std::vector<Array> CoreMLModule::run(const std::map<std::string, Array>& feeds) {
  Impl& I = *impl_;
  objc::Pool pool;
  id dict = send(objc::cls("NSMutableDictionary"), "dictionary"), err = nullptr;
  for (size_t k = 0; k < prog_.inputs.size(); k++) {
    const CInput& in = prog_.inputs[k];
    Array a = feed_of(feeds, in, "CoreMLModule");
    if (in.dtype == DType::Bool) a.dtype = DType::Int32;
    const Shape s = ms(in.shape);
    id arr = send(send(objc::cls("MLMultiArray"), "alloc"), "initWithShape:dataType:error:", shape_of(s), in.dtype == DType::Float32 ? 65568L : 131104L, &err);
    if (!arr) throw Error("CoreMLModule: no array for input " + in.name + ": " + objc::error_text(err));
    send(arr, "autorelease");
    std::vector<unsigned char> raw = raw_of(a);
    copy_elements(arr, s, raw.data(), true);
    send<void>(dict, "setObject:forKey:", arr, objc::str("in" + std::to_string(k)));
  }
  id features = send(send(objc::cls("MLDictionaryFeatureProvider"), "alloc"), "initWithDictionary:error:", dict, &err);
  if (!features) throw Error("CoreMLModule: the inputs: " + objc::error_text(err));
  objc::release(I.features);
  I.features = features;
  id got = predict(I.model, features);
  std::vector<Array> out;
  for (size_t k = 0; k < prog_.outputs.size(); k++) {
    const COutput& o = prog_.outputs[k];
    id arr = send(send(got, "featureValueForName:", objc::str("out" + std::to_string(k))), "multiArrayValue");
    if (!arr) throw Error("CoreMLModule: no output " + std::to_string(k));
    std::vector<unsigned char> raw(static_cast<size_t>(numel(o.shape)) * 4);
    copy_elements(arr, ms(o.shape), raw.data(), false);
    Array a = array_of(o.dtype == DType::Bool ? DType::Int32 : o.dtype, o.shape, raw.data());
    if (o.dtype == DType::Bool) {
      a.dtype = DType::Bool;
      for (Scalar& v : a.data) v = Scalar::from_int(DType::Bool, v.i);
    }
    out.push_back(std::move(a));
  }
  return out;
}

double CoreMLModule::time_ms(int iters) {
  if (!impl_->features) throw Error("CoreMLModule: time_ms needs a run first");
  std::vector<double> ts;
  for (int i = 0; i < std::max(1, iters); i++) {
    objc::Pool pool;
    const auto t0 = std::chrono::steady_clock::now();
    predict(impl_->model, impl_->features);
    ts.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(ts.begin(), ts.end());
  return ts[ts.size() / 2];
}

std::vector<CoreMLModule::Placement> CoreMLModule::plan() const {
  objc::Pool pool;
  id cls = objc::cls("MLComputePlan");
  if (!cls) throw Error("CoreMLModule: plan() needs macOS 14.4");
  Handler h;
  send<void>(cls, "loadContentsOfURL:configuration:completionHandler:", url_of(impl_->compiled), impl_->config, static_cast<void*>(&h.block));
  h.wait();
  if (!h.result) throw Error("CoreMLModule: no compute plan: " + h.error);
  id plan = send(h.result, "autorelease");
  id fn = send(send(send(send(plan, "modelStructure"), "program"), "functions"), "objectForKey:", objc::str("main"));
  id ops = send(send(fn, "block"), "operations");
  std::vector<Placement> out;
  for (unsigned long k = 0, n = send<unsigned long>(ops, "count"); k < n; k++) {
    id o = send(ops, "objectAtIndex:", k);
    Placement p;
    p.op = objc::text(send(o, "operatorName"));
    if (id use = send(plan, "computeDeviceUsageForMLProgramOperation:", o)) {
      const std::string c = class_of(send(use, "preferredComputeDevice"));
      p.device = c == "MLNeuralEngineComputeDevice" ? "ANE" : c == "MLGPUComputeDevice" ? "GPU" : c == "MLCPUComputeDevice" ? "CPU" : "";
    }
    out.push_back(p);
  }
  return out;
}

}  // namespace nfcuop
