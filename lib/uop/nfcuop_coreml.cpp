// nfcuop Core ML back end (nfcuop_coreml.hpp): the renderer to an ML Program, written as protobuf by hand (the messages of
// coremltools' Model.proto, FeatureTypes.proto and MIL.proto), and the runtime over CoreML.framework (nfcuop_objc.hpp).
#include "nfcuop_coreml.hpp"
#include "nfcuop_window.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <limits>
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

enum MilType { kBool = 1, kString = 2, kF16 = 10, kF32 = 11, kI8 = 21, kI32 = 23, kI4 = 25 };   // MILSpec.DataType

const char* mil_name(MilType t) {
  switch (t) {
    case kBool: return "bool";
    case kString: return "string";
    case kF16: return "fp16";
    case kF32: return "fp32";
    case kI8: return "int8";
    case kI32: return "int32";
    case kI4: return "int4";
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
  std::vector<std::string> refs = {};   // the values it names
  bool list = false;   // pb is a whole argument, of several values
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

// With fewer reductions than this in a program, the ANE's compiler has not been seen to give one another's values.
constexpr int kMixed = 4;

class Renderer {
 public:
  // `products`: Float16 sums as products with ones.
  Renderer(const CoreMLOptions& o, bool products) : opt_(o), products_(products), fl_(o.fp16 || o.ane || o.weight_bits != 16 ? kF16 : kF32) {
    if (o.weight_bits != 16 && o.weight_bits != 8 && !(o.weight_bits == 4 && o.ane)) throw Error("render_coreml: weights of " + std::to_string(o.weight_bits) + " bits: 16, 8, or 4 with CoreMLOptions::ane");
  }
  // Whether the program has the reductions that the ANE's compiler can mix up: a Float16 sum and three others (see sum()).
  bool mixes() const { return summed_ && reductions_ >= kMixed; }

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
      const MilType t = edge(u->dtype);
      desc.m(1, feature(f, s, t));
      fn.m(1, Pb().s(1, f).m(2, tensor_type(t, s)));
      params += (params.empty() ? "" : ", ") + mil_type(t, s) + " " + f;
      prog_.inputs.push_back(CInput{name, u->dtype, u->shape, {}, {}});
      vals_[u] = convert(Val{f, s, t}, mil(u));
    }
    prog_.half = fl_ == kF16;
    prog_.ane = opt_.ane;
    if (prog_.inputs.empty()) throw Error("render_coreml: a Core ML model needs an input");
    Pb block;
    std::vector<std::string> outs;
    std::map<std::string, int> given;   // a value that several outputs have is one feature: twice in a program, the ANE's compiler mixes it up
    for (const UOp* r : roots) {
      const std::string f = "out" + std::to_string(outs.size());
      Val v = full(value(r), ms(r->shape));
      const MilType t = edge(r->dtype);
      prog_.outputs.push_back(COutput{r->dtype, r->shape, {}, {}});
      const auto [same, fresh] = given.insert({elements_of(v) + mil_name(t), static_cast<int>(outs.size())});
      prog_.features.push_back(same->second);
      if (!fresh) continue;
      if (v.t != t) op("cast", {{"x", ref(v)}, {"dtype", text(mil_name(t))}}, v.shape, t, f);
      else if (!opt_.ane && source_.count(v.name) && (t == kF16 || t == kF32))   // Core ML's CPU code (macOS 26) can end the process at an output that is a reshape
        op("mul", {{"x", ref(v)}, {"y", ref(constant(t, Shape(v.shape.size(), 1), 1))}}, v.shape, t, f);
      else op("identity", {{"x", ref(v)}}, v.shape, t, f);
      desc.m(10, feature(f, v.shape, t));
      outs.push_back(f);
    }
    emit(outs);
    for (const std::string& f : outs) {
      block.s(2, f);
      results += (results.empty() ? "" : ", ") + f;
    }
    prog_.text = "program(1.0)\n{\n    func main<" + std::string(prog_.compressed && opt_.weight_bits == 4 ? "ios18" : "ios16") + ">(" + params + ") {\n" + prog_.text + "    } -> (" + results + ");\n}\n";   // CoreML6 is ios16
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
  bool products_;
  int reductions_ = 0;   // of Float16
  bool summed_ = false;  // one of them is a sum
  MilType fl_;
  CoreMLProgram prog_;
  Pb ops_;
  int next_ = 0;
  // An operation. They are written at the end, without those whose results nothing uses.
  struct Node {
    std::string type;
    Args args;
    Shape shape;
    MilType t;
    std::string out;
    Lit val;
    bool has_val;
    std::function<std::string()> blob;   // the elements of a constant in weight.bin
    int bits = 16;   // 8 or 4: they are floats, to be stored in so many bits with a scale for each row
  };
  std::vector<Node> nodes_;
  // What transposes and reshapes made of another tensor: its axes longer than 1 are the base's axes `order`, in that order. So a
  // chain of them is one transpose at most.
  struct View { Val base; std::vector<size_t> order; };
  std::unordered_map<std::string, View> views_;
  std::unordered_map<std::string, Val> source_;   // what a reshape reshaped
  std::map<std::string, Val> made_;   // the views there are, by base, order and shape
  std::unordered_map<std::string, const Array*> data_;   // the Float32 weights
  std::unordered_map<std::string, Val> shaped_;          // the same in other shapes
  std::unordered_map<const UOp*, Val> vals_;
  std::unordered_map<const UOp*, bool> constant_;
  std::set<std::string> sums_;   // the matmuls that are sums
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

  // The type of an input or output: that of the Float32 nodes, or Int32 (also for a Bool, but for the ANE alone, which takes no Int32).
  // Float32 around a Float16 program would be casts, with which the ANE's compiler still mixes reductions up (see reduce).
  MilType edge(DType d) const { return d == DType::Float32 || (opt_.ane && d == DType::Bool) ? fl_ : kI32; }

  static Pb feature(const std::string& name, const Shape& s, MilType t) {   // a FeatureDescription of a multi-array
    std::string dims;
    for (int64_t d : s) { Pb v; v.varint(static_cast<uint64_t>(d)); dims += v.b; }
    return Pb().s(1, name).m(3, Pb().m(5, Pb().s(1, dims).i(2, t == kF32 ? 65568 : t == kF16 ? 65552 : 131104)));
  }

  // ---- values of parameters ----
  // `elements`: in the text, "[1, 2]" for a tensor and "1" for a scalar
  static Lit immediate(MilType t, const Shape& shape, const Pb& tensor, const std::string& elements) {
    return {Pb().m(2, tensor_type(t, shape)).m(3, Pb().m(1, tensor)), mil_type(t, shape) + "(" + elements + ")"};
  }
  static Lit bound(const Lit& value) { return {Pb().m(2, value.pb), value.s}; }
  static Lit ref(const Val& v) { return {Pb().s(1, v.name), v.name, {v.name}}; }
  static Lit refs(const std::vector<Val>& vs) {
    Lit l;
    l.list = true;
    for (const Val& v : vs) {
      l.pb.m(1, ref(v).pb);
      l.s += (l.s.empty() ? "(" : ", ") + v.name;
      l.refs.push_back(v.name);
    }
    l.s += ")";
    return l;
  }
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
    nodes_.push_back(Node{type, args, shape, t, out, val ? *val : Lit{}, val != nullptr, {}});
    return Val{out, shape, t};
  }
  void emit(const std::vector<std::string>& outs) {
    std::set<std::string> used(outs.begin(), outs.end());
    std::vector<bool> live(nodes_.size());
    for (size_t k = nodes_.size(); k-- > 0;) {
      if (!used.count(nodes_[k].out)) continue;
      live[k] = true;
      for (const auto& a : nodes_[k].args) used.insert(a.second.refs.begin(), a.second.refs.end());
    }
    for (size_t k = 0; k < nodes_.size(); k++)
      if (live[k]) write(nodes_[k]);
  }
  void write(Node& n) {
    if (n.bits != 16) return write_compressed(n);
    if (n.blob) {
      n.val = blob(n.t, n.shape, n.blob());
      n.has_val = true;
    }
    Pb o;
    o.s(1, n.type);
    std::string params;
    for (const auto& a : n.args) {
      o.entry(2, a.first, a.second.list ? a.second.pb : Pb().m(1, a.second.pb));
      params += (params.empty() ? "" : ", ") + a.first + " = " + a.second.s;
    }
    o.m(3, Pb().s(1, n.out).m(2, tensor_type(n.t, n.shape)));
    o.entry(5, "name", string(n.out).pb);
    if (n.has_val) o.entry(5, "val", n.val.pb);
    ops_.m(3, o);
    prog_.operations++;
    prog_.windows += n.type == "conv" || n.type == "max_pool";
    prog_.matmuls += n.type == "matmul" && !sums_.count(n.out);
    prog_.text += "        " + mil_type(n.t, n.shape) + " " + n.out + " = " + n.type + "(" + params + ")[name = " + string(n.out).s + (n.has_val ? ", val = " + n.val.s : "") + "];\n";
  }
  // [rows, ...] weights as integers of `bits` bits, each row with a scale of its own, and the operation that Core ML and the ANE's compiler
  // take for "weights stored so" (the ANE expands them as it reads them)
  void write_compressed(const Node& n) {
    const std::string raw = n.blob();
    const size_t rows = static_cast<size_t>(n.shape[0]), k = static_cast<size_t>(numel(n.shape)) / rows;
    const int most = (1 << (n.bits - 1)) - 1;
    std::string stored(rows * k * static_cast<size_t>(n.bits) / 8, '\0');
    std::vector<uint16_t> scales(rows);
    std::vector<float> row(k);
    for (size_t r = 0; r < rows; r++) {
      std::memcpy(row.data(), raw.data() + r * k * 4, k * 4);
      float top = 0;
      for (float v : row) top = std::max(top, std::fabs(v));
      if (!std::isfinite(top)) throw Error("render_coreml: weights that are not finite cannot be stored in " + std::to_string(n.bits) + " bits");
      scales[r] = half_of(top / static_cast<float>(most));
      if (scales[r] == 0) scales[r] = half_of(1);   // (all of them 0, or below what Float16 has)
      const float scale = float_of_half(scales[r]);
      for (size_t c = 0; c < k; c++) {
        const int q = static_cast<int>(std::max<float>(static_cast<float>(-most), std::min(static_cast<float>(most), std::nearbyint(row[c] / scale))));
        const size_t at = r * k + c;
        if (n.bits == 8) stored[at] = static_cast<char>(q);
        else stored[at / 2] = static_cast<char>(static_cast<unsigned char>(stored[at / 2]) | (q & 15) << (at % 2 * 4));
      }
    }
    const Lit data = blob(n.bits == 8 ? kI8 : kI4, n.shape, stored);
    const std::string name = string(n.out).s;
    prog_.operations++;
    prog_.compressed++;
    prog_.text += "        " + mil_type(n.t, n.shape) + " " + n.out;
    if (n.bits == 4) {   // (ANEModule's only: there is no message of it)
      Shape each(n.shape.size(), 1);
      each[0] = n.shape[0];
      prog_.text += " = constexpr_blockwise_shift_scale(data = " + data.s + ", scale = " + blob(kF16, each, packed(scales)).s + ")[name = " + name + "];\n";
      return;
    }
    const Lit scale = blob(kF16, {n.shape[0]}, packed(scales)), axis = number(kI32, {}, 0);
    const Lit zero = immediate(kI8, {}, Pb().m(7, Pb().s(1, std::string(1, '\0'))), "0");
    Pb o;
    o.s(1, "constexpr_affine_dequantize").m(3, Pb().s(1, n.out).m(2, tensor_type(n.t, n.shape)));
    o.entry(5, "name", string(n.out).pb).entry(5, "axis", axis.pb).entry(5, "quantized_data", data.pb).entry(5, "scale", scale.pb).entry(5, "zero_point", zero.pb);
    ops_.m(3, o);
    prog_.text += " = constexpr_affine_dequantize()[axis = " + axis.s + ", name = " + name + ", quantized_data = " + data.s + ", scale = " + scale.s + ", zero_point = " + zero.s + "];\n";
  }
  Val constant(MilType t, const Shape& shape, double v) {
    const Lit val = number(t, shape, v);
    return op("const", {}, shape, t, "", &val);
  }
  Val convert(const Val& v, MilType t) {
    if (t == kBool && v.t == kF16) return above(v, 0.5);
    return v.t == t ? v : op("cast", {{"x", ref(v)}, {"dtype", text(mil_name(t))}}, v.shape, t);
  }
  static std::vector<size_t> long_axes(const Shape& s) {
    std::vector<size_t> r;
    for (size_t k = 0; k < s.size(); k++) if (s[k] > 1) r.push_back(k);
    return r;
  }
  View view(const Val& v) const {
    const auto it = views_.find(v.name);
    return it != views_.end() ? it->second : View{v, long_axes(v.shape)};
  }
  Val as(const View& w, const Shape& s) {   // the base's axes w.order at s's axes longer than 1
    const Val& b = w.base;
    std::string key = b.name + to_string(s);
    for (size_t k : w.order) key += "," + std::to_string(k);
    const auto it = made_.find(key);
    if (it != made_.end()) return it->second;
    Val r = b;
    if (std::is_sorted(w.order.begin(), w.order.end())) {
      if (b.shape != s) return made_[key] = regroup(b, s, &w);
    } else {
      Shape perm, to;
      std::vector<size_t> ones;
      for (size_t k = 0; k < b.shape.size(); k++) if (b.shape[k] == 1) ones.push_back(k);
      size_t next = 0, one = 0;
      if (s.size() == b.shape.size())
        for (int64_t d : s) perm.push_back(static_cast<int64_t>(d > 1 ? w.order[next++] : ones[one++]));
      else {
        for (size_t k : w.order) perm.push_back(static_cast<int64_t>(k));
        for (size_t k : ones) perm.push_back(static_cast<int64_t>(k));
      }
      for (int64_t k : perm) to.push_back(b.shape[static_cast<size_t>(k)]);
      r = op("transpose", {{"x", ref(b)}, {"perm", ints(perm)}}, to, b.t);
      views_[r.name] = w;
      if (to != s) r = op("reshape", {{"x", ref(r)}, {"shape", ints(s)}}, s, b.t);
    }
    if (r.name != b.name) views_[r.name] = w;
    return made_[key] = r;
  }
  Val reshape(const Val& v, const Shape& s) {
    if (v.shape == s) return v;
    const View w = view(v);
    const std::vector<size_t> a = long_axes(v.shape), b = long_axes(s);
    bool same = a.size() == b.size();
    for (size_t k = 0; same && k < a.size(); k++) same = v.shape[a[k]] == s[b[k]];
    if (same) return as(w, s);
    return regroup(std::is_sorted(w.order.begin(), w.order.end()) ? w.base : v, s, nullptr);
  }
  // The name of the tensor that has v's elements in v's order.
  std::string elements_of(const Val& v) const {
    const View w = view(v);
    const std::string& name = std::is_sorted(w.order.begin(), w.order.end()) ? w.base.name : v.name;
    const auto it = source_.find(name);
    return it != source_.end() ? it->second.name : name;
  }
  // One reshape for a chain of them. (By way of 5 axes and back, the ANE's compiler on macOS 26 can swap two axes.)
  Val regroup(const Val& v, const Shape& s, const View* w) {
    const auto it = source_.find(v.name);
    const Val from = it != source_.end() ? it->second : v;
    if (from.shape == s) return from;
    const auto data = data_.find(from.name);
    if (data != data_.end()) {   // weights are written in the shape: of a product with a reshape of a constant the ANE's compiler (macOS 26) can make another
      const Array* a = data->second;
      const MilType t = from.t;
      Val& c = shaped_[from.name + to_string(s)];
      if (c.name.empty()) c = elements(s, t, [a, t] { return floats(t, a->data.size(), [a](size_t k) { return a->data[k].f; }); });
      const Val r = c;
      data_[r.name] = a;
      source_[r.name] = from;
      if (w) views_[r.name] = *w;
      return r;
    }
    const Val r = op("reshape", {{"x", ref(from)}, {"shape", ints(s)}}, s, v.t);
    source_[r.name] = from;
    if (w) views_[r.name] = *w;
    return r;
  }
  Val transpose(const Val& v, const Shape& perm) {
    const View w = view(v);
    const std::vector<size_t> a = long_axes(v.shape);
    View to{w.base, {}};
    Shape s;
    for (int64_t p : perm) {
      const size_t k = static_cast<size_t>(p);
      s.push_back(v.shape[k]);
      if (v.shape[k] > 1) to.order.push_back(w.order[static_cast<size_t>(std::find(a.begin(), a.end(), k) - a.begin())]);
    }
    return as(to, s);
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
    // A square goes by way of an identity: the ANE's compiler (macOS 26) refuses some programs with sqrt(v * v + 1) and a reduction of v,
    // for a sum v, as mul(v, v) and as square(v)
    const Val y = type == "mul" && a.name == b.name && t == kF16 ? unary("identity", b) : b;
    return op(type, {{"x", ref(a)}, {"y", ref(y)}}, s, t);
  }
  Val unary(const std::string& type, const Val& a) { return op(type, {{"x", ref(a)}}, a.shape, a.t); }
  Val times(const Val& a, double c) { return binary("mul", a, constant(a.t, Shape(a.shape.size(), 1), c), a.t); }

  void weight(const UOp* u, const Array& a) {
    if (a.dtype != u->dtype || a.shape != u->shape)
      refuse(u, "the weights " + u->name + " are " + name(a.dtype) + to_string(a.shape));
    const MilType t = mil(u);
    const Shape s = ms(u->shape);
    const size_t n = a.data.size();
    if (t == kF16 || t == kF32) {
      vals_[u] = elements(s, t, [&a, n, t] {
        return floats(t, n, [&a](size_t k) { return a.data[k].f; });
      });
      data_[vals_[u].name] = &a;
      return;
    }
    Pb d;
    std::vector<std::string> e;
    for (size_t k = 0; k < n; k++) {
      d.varint(static_cast<uint64_t>(a.data[k].i));
      e.push_back(mil_number(t, static_cast<double>(a.data[k].i)));
    }
    const Lit val = immediate(t, s, Pb().m(t == kBool ? 3 : 2, Pb().s(1, d.b)), mil_elements(s, e));
    vals_[u] = op("const", {}, s, t, "", &val);
  }
  Val elements(const Shape& s, MilType t, std::function<std::string()> blob) {   // a constant in weight.bin
    const Val v = op("const", {}, s, t);
    nodes_.back().blob = std::move(blob);
    return v;
  }
  template <typename F>
  static std::string floats(MilType t, size_t n, F at) {
    if (t == kF16) {
      std::vector<uint16_t> h(n);
      for (size_t k = 0; k < n; k++) h[k] = half_of(static_cast<float>(at(k)));
      return packed(h);
    }
    std::vector<float> h(n);
    for (size_t k = 0; k < n; k++) h[k] = static_cast<float>(at(k));
    return packed(h);
  }
  Lit blob(MilType t, const Shape& s, const std::string& data) {   // 64 bytes that describe it, then its data, both at multiples of 64
    const uint64_t at = weights_.size();
    struct { uint32_t sentinel, type; uint64_t bytes, offset, reserved[5]; } meta = {0xDEADBEEFu, t == kF16 ? 1u : t == kF32 ? 2u : t == kI8 ? 4u : 8u, data.size(), at + 64, {}};
    weights_.append(reinterpret_cast<const char*>(&meta), 64);
    weights_ += data;
    weights_.resize((weights_.size() + 63) / 64 * 64, '\0');
    blobs_++;
    return {Pb().m(2, tensor_type(t, s)).m(5, Pb().s(1, kWeights).i(2, static_cast<int64_t>(at))),
            mil_type(t, s) + "(BLOBFILE(path = " + string(kWeights).s + ", offset = tensor<uint64, []>(" + std::to_string(at) + ")))"};
  }

  // Whether a node's value is known when the model compiles: it reads no input.
  bool is_constant(const UOp* u) {
    const auto it = constant_.find(u);
    if (it != constant_.end()) return it->second;
    bool c = u->op != Op::Var || opt_.weights.count(u->name) != 0;
    for (const UOp* s : u->src) c = c && is_constant(s);
    return constant_[u] = c;
  }

  // The x that u is a multiple of, with constant factors, in x's shape or another; and constants added, which can be 0.
  const UOp* multiple_of(const UOp* u) {
    for (;;) {
      if (is_movement(u->op) || u->op == Op::Neg) u = u->src[0];
      else if ((u->op == Op::Mul || u->op == Op::FDiv || u->op == Op::Add || u->op == Op::Sub) && is_constant(u->src[1])) u = u->src[0];
      else if ((u->op == Op::Mul || u->op == Op::Add || u->op == Op::Sub) && is_constant(u->src[0])) u = u->src[1];
      else return u;
    }
  }

  // ---- what the ANE has no operation for (CoreMLOptions::ane) ----
  // Written with operations it has, to about Float16's precision.
  Val like(const Val& v, double c) { return constant(v.t, Shape(v.shape.size(), 1), c); }
  Val plus(const Val& a, double c) { return binary("add", a, like(a, c), a.t); }
  Val minus(double c, const Val& a) { return binary("sub", like(a, c), a, a.t); }
  Val add(const Val& a, const Val& b) { return binary("add", a, b, a.t); }
  Val mul(const Val& a, const Val& b) { return binary("mul", a, b, a.t); }
  Val div(const Val& a, const Val& b) { return binary("real_div", a, b, a.t); }
  Val above(const Val& a, double c) { return binary("greater", a, like(a, c), kBool); }
  Val below(const Val& a, double c) { return binary("less", a, like(a, c), kBool); }
  Val pick(const Val& c, const Val& x, const Val& y) {
    Shape s = c.shape;
    for (size_t k = 0; k < s.size(); k++) s[k] = std::max({s[k], x.shape[k], y.shape[k]});
    return op("select", {{"cond", ref(full(c, s))}, {"a", ref(full(x, s))}, {"b", ref(full(y, s))}}, s, x.t);
  }
  Val signed_as(const Val& r, const Val& x) { return pick(below(x, 0), times(r, -1), r); }   // r >= 0 with the sign of x
  Val poly(const Val& x, const std::vector<double>& c) {   // c[0] + c[1] x + ...
    Val r = plus(times(x, c.back()), c[c.size() - 2]);
    for (size_t k = c.size() - 2; k-- > 0;) r = plus(mul(r, x), c[k]);
    return r;
  }
  Val log(const Val& x) { return op("log", {{"x", ref(x)}, {"epsilon", bound(number(x.t, {}, 0))}}, x.shape, x.t); }
  Val atan2(const Val& y, const Val& x, bool right) {   // right: x is never below 0
    const Val ay = unary("abs", y), ax = right ? x : unary("abs", x);
    const Val hi = binary("maximum", ay, ax, y.t), lo = binary("minimum", ay, ax, y.t);
    const Val t = div(lo, pick(above(hi, 0), hi, like(hi, 1)));
    Val r = mul(t, poly(mul(t, t), {0.99997726, -0.33262347, 0.19354346, -0.11643287, 0.05265332, -0.01172120}));   // on [0, 1]
    r = pick(binary("greater", ay, ax, kBool), minus(M_PI / 2, r), r);
    if (!right) r = pick(below(x, 0), minus(M_PI, r), r);
    return signed_as(r, y);
  }
  Val log1p(const Val& x) {   // a series near 0
    const Val s = mul(x, poly(x, {1, -1. / 2, 1. / 3, -1. / 4, 1. / 5, -1. / 6, 1. / 7, -1. / 8}));
    return pick(below(unary("abs", x), 0.3), s, pick(above(x, 1000), log(x), log(plus(x, 1))));   // (the ANE gives log(x + 1) = 0 from 32767)
  }
  Val expm1(const Val& x) {
    const Val s = mul(x, poly(x, {1, 1. / 2, 1. / 6, 1. / 24, 1. / 120, 1. / 720}));
    return pick(below(unary("abs", x), 0.7), s, plus(unary("exp", x), -1));
  }
  Val half_exp(const Val& x) {   // exp(x) / 2, also where exp(x) is above 65504
    const Val e = unary("exp", times(x, 0.5));
    return mul(times(e, 0.5), e);
  }
  bool composed(const UOp* u, Val* out) {
    if (!opt_.ane || u->dtype != DType::Float32) return false;
    auto X = [&](size_t k = 0) { return value(u->src[k]); };
    switch (u->op) {
      case Op::Tan: { const Val x = X(); *out = div(unary("sin", x), unary("cos", x)); return true; }
      case Op::Atan: { const Val x = X(); *out = atan2(x, like(x, 1), true); return true; }   // (the ANE's atan is up to 0.03 off)
      case Op::Atan2: { const Val y = X(), x = X(1); *out = atan2(y, x, false); return true; }
      case Op::Asin: { const Val x = X(); *out = atan2(x, unary("sqrt", mul(minus(1, x), plus(x, 1))), true); return true; }
      case Op::Acos: { const Val x = X(); *out = times(atan2(unary("sqrt", minus(1, x)), unary("sqrt", plus(x, 1)), true), 2); return true; }
      case Op::Cosh: { const Val x = X(); *out = add(half_exp(x), half_exp(times(x, -1))); return true; }
      case Op::Sinh: {   // (e + e / (e + 1)) / 2 with e = exp(|x|) - 1
        const Val x = X(), a = unary("abs", x), e = expm1(a);
        const Val small = times(add(e, div(e, plus(e, 1))), 0.5);
        *out = signed_as(pick(above(a, 5), half_exp(a), small), x);
        return true;
      }
      case Op::Asinh: {
        const Val x = X(), a = unary("abs", x);
        const Val small = log1p(add(a, div(mul(a, a), plus(unary("sqrt", plus(mul(a, a), 1)), 1))));
        *out = signed_as(pick(above(a, 100), plus(log(a), M_LN2), small), x);
        return true;
      }
      case Op::Acosh: {   // log1p(d + sqrt(d (d + 2))) with d = x - 1
        const Val x = X(), d = plus(x, -1);
        *out = pick(above(x, 100), plus(log(x), M_LN2), log1p(add(d, unary("sqrt", mul(d, plus(d, 2))))));
        return true;
      }
      case Op::Atanh: { const Val x = X(), a = unary("abs", x); *out = signed_as(times(log1p(div(times(a, 2), minus(1, a))), 0.5), x); return true; }
      case Op::Log1p: *out = log1p(X()); return true;
      case Op::Expm1: *out = expm1(X()); return true;
      default: return false;
    }
  }
  // Two Bools: the ANE has not and select, but no and, or and xor.
  Val both(const std::string& type, const Val& a, const Val& b) {
    if (!opt_.ane) return binary(type, a, b, kBool);
    const Val x = convert(a, kF16), y = convert(b, kF16);
    if (type == "logical_xor") return binary("not_equal", x, y, kBool);
    return above(binary(type == "logical_and" ? "minimum" : "maximum", x, y, kF16), 0.5);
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
    auto logical = [&](const char* type) { const Val x = X(0), y = X(1); return both(type, x, y); };
    Val made;
    if (composed(u, &made) || windowed(u, &made)) return made;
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
        return times(log(X(0)), u->op == Op::Log2 ? 1.4426950408889634 : 0.43429448190325182);
      }
      case Op::Add: return two("add");
      case Op::Sub: return two("sub");
      case Op::Mul: return two("mul");
      case Op::FDiv: return two("real_div");
      case Op::Max: {
        if (b) return logical("logical_or");
        // Of max(p * x, q * x) the ANE's compiler (macOS 26) makes a leaky ReLU, which is wrong for some p and q: max(x, 2 * x), max(-x, 0 * x)
        const UOp* of = multiple_of(u->src[0]);
        if (fl_ != kF16 || t != kF16 || is_constant(of) || of != multiple_of(u->src[1])) return two("maximum");
        const Val x = X(0), y = X(1);
        return pick(binary("less", x, y, kBool), y, x);
      }
      case Op::CmpLt:
        if (b) { const Val x = unary("logical_not", X(0)), y = X(1); return both("logical_and", x, y); }
        {
          // The ANE compiler (macOS 26) computes less(c, y) with a constant c as less(y, c): the constant goes second.
          const Val x = X(0), y = X(1);
          return is_constant(u->src[0]) ? binary("greater", y, x, t) : binary("less", x, y, t);
        }
      case Op::CmpNe: return b ? logical("logical_xor") : two("not_equal");
      case Op::And: if (b) return logical("logical_and"); break;
      case Op::Or: if (b) return logical("logical_or"); break;
      case Op::Xor: if (b) return logical("logical_xor"); break;
      case Op::Where: {
        const Val c = X(0), x = X(1), y = X(2);
        return pick(c, x, y);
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

  // A chain of products over the positions of a kernel, as one conv, and so a chain of sums, with ones; a chain of maxima as a max_pool
  // (nfcuop_window.hpp). The ANE's compiler (macOS 26, M4) refuses a conv with a kernel wider than 15 or higher than 31, which is made of
  // several, and a max_pool with a stride of 3 or above 4 or a kernel above 8, which keeps its chain.
  bool windowed(const UOp* u, Val* made) {
    static const bool off = std::getenv("NFCUOP_COREML_NO_CONV") != nullptr;
    window::Window w;
    if (off || (u->op != Op::Add && u->op != Op::Max) || is_constant(u)) return false;
    auto weights_of = [&](const UOp* v) -> const Array* {
      const auto it = opt_.weights.find(v->name);
      return it == opt_.weights.end() || it->second.dtype != DType::Float32 || it->second.shape != v->shape ? nullptr : &it->second;
    };
    if (!window::match_window(u, weights_of, &w)) return false;
    const bool max = w.kind == window::Window::Max;
    if (max) unpadded(&w);
    if (w.kind == window::Window::Sum) {
      w.groups = w.channels;
      w.weights.assign(static_cast<size_t>(w.channels * w.kernel[0] * w.kernel[1]), 1.0f);
    }
    if (!max && std::max(w.stride[0], w.stride[1]) > 2 && std::max(w.dilation[0], w.dilation[1]) > 1) spread(&w);   // (refused too)
    // (the limits are of the places from the first to the last: with a dilation, some programs with an operation after the conv are refused)
    const int64_t most[2] = {max ? 8 : 30 / w.dilation[0] + 1, max ? 8 : 14 / w.dilation[1] + 1};
    if (max)
      for (size_t k = 0; k < 2; k++)
        if (w.kernel[k] > most[k] || w.stride[k] == 3 || w.stride[k] > 4 || w.dilation[k] > 1 || (!w.infinite && w.from[k] < 0) || (w.infinite && 2 * -w.from[k] > w.kernel[k]) ||
            w.from[k] + (w.out[k] - 1) * w.stride[k] + w.kernel[k] > w.in[k] + (w.infinite ? w.kernel[k] / 2 : 0)) return false;
    const int64_t parts[2] = {(w.kernel[0] + most[0] - 1) / most[0], (w.kernel[1] + most[1] - 1) / most[1]};
    if (parts[0] * parts[1] > 16) return false;
    Val x = reshape(transpose(full(value(w.x), ms(w.x->shape)), w.perm), axes_of(w, {w.batch, w.channels, w.in[0], w.in[1]}));
    // Core ML's CPU code (macOS 26) gives a conv of a reshaped input other elements, if the last axis is no multiple of 64 bytes: not of a copy
    if (!opt_.ane && source_.count(x.name)) x = times(x, 1);
    Val y;
    if (patches(x, w, &y)) {
      *made = reshape(transpose(reshape(y, w.digits), w.back), ms(u->shape));
      return true;
    }
    for (int64_t i = 0; i < parts[0]; i++)   // a larger kernel is the sum of kernels beside each other
      for (int64_t j = 0; j < parts[1]; j++) {
        Val part;
        if (!windowed_part(x, w, {w.kernel[0] * i / parts[0], w.kernel[1] * j / parts[1]}, {w.kernel[0] * (i + 1) / parts[0], w.kernel[1] * (j + 1) / parts[1]}, &part)) continue;
        y = y.name.empty() ? part : binary("add", y, part, y.t);
      }
    if (y.name.empty()) return false;
    *made = reshape(transpose(reshape(y, w.digits), w.back), ms(u->shape));
    return true;
  }
  // Large kernels beside each other (the patches of a vision transformer): one product with the patches as rows. Of these sizes a conv is
  // slower on the ANE, up to four times, or refused by its compiler (macOS 26, M4); it is faster up to 12, and for 16.
  bool patches(const Val& x, const window::Window& w, Val* made) {
    if (w.kind != window::Window::Conv || w.batch != 1 || w.groups != 1 || x.t != kF16) return false;
    for (size_t k = 0; k < 2; k++)
      if (w.kernel[k] <= 12 || w.kernel[k] == 16 || w.stride[k] != w.kernel[k] || w.dilation[k] != 1 || w.from[k] != 0 || w.out[k] * w.kernel[k] > w.in[k]) return false;
    const int64_t n = w.out[0] * w.out[1], size = w.channels * w.kernel[0] * w.kernel[1];
    const Shape cut{1, w.channels, w.out[0] * w.kernel[0], w.out[1] * w.kernel[1]};
    Val p = x;
    if (cut != x.shape) p = op("slice_by_size", {{"x", ref(p)}, {"begin", ints({0, 0, 0, 0})}, {"size", ints(cut)}}, cut, p.t);
    p = reshape(transpose(reshape(p, {w.channels, w.out[0], w.kernel[0], w.out[1], w.kernel[1]}), {1, 3, 0, 2, 4}), {n, size});
    const auto data = std::make_shared<std::vector<float>>(w.weights.size());   // [size, outputs]
    for (int64_t o = 0; o < w.outputs; o++)
      for (int64_t k = 0; k < size; k++) (*data)[static_cast<size_t>(k * w.outputs + o)] = w.weights[static_cast<size_t>(o * size + k)];
    const Val f = elements({size, w.outputs}, kF16, [data] { return floats(kF16, data->size(), [&](size_t k) { return (*data)[k]; }); });
    const Val y = op("matmul", {{"x", ref(p)}, {"y", ref(f)}, {"transpose_x", flag(false)}, {"transpose_y", flag(false)}}, {n, w.outputs}, p.t);
    *made = reshape(transpose(y, {1, 0}), {1, w.outputs, w.out[0], w.out[1]});
    return true;
  }
  // A maximum of where(pad(true), pad(x), -inf) is one of x, whose outside is -inf, as a max_pool's is.
  static void unpadded(window::Window* w) {
    const UOp* u = w->x;
    if (u->op != Op::Where) return;
    const UOp *mask = u->src[0], *pad = u->src[1], *out = u->src[2];
    if (mask->op != Op::Pad || pad->op != Op::Pad || mask->arg != pad->arg || !mask->src[0]->is_const() || !mask->src[0]->value.i || !out->is_const() ||
        out->value.f != -std::numeric_limits<double>::infinity()) return;
    const size_t r = u->shape.size(), first = r - (w->one ? 1 : 2);   // w->perm[first]: the first spatial axis
    for (size_t k = 0; k < first; k++) {
      const size_t axis = static_cast<size_t>(w->perm[k]);
      if (pad->arg[axis] || pad->arg[r + axis]) return;
    }
    w->x = pad->src[0];
    w->infinite = true;
    for (size_t k = first; k < r; k++) {
      const size_t axis = static_cast<size_t>(w->perm[k]);
      w->from[k - first] -= pad->arg[axis];
      w->in[k - first] = w->x->shape[axis];
    }
  }
  // Shapes of a window along one axis are without the second one, but for the ANE's compiler: it takes them so too, and Core ML's CPU
  // code (macOS 26) reads a reshaped input of [n, c, l, 1] at other places.
  Shape axes_of(const window::Window& w, Shape s) const {
    if (w.one && !opt_.ane) s.pop_back();
    return s;
  }
  // The conv or max_pool of x with the kernel's places begin <= at < end; false if all that they read is outside of x.
  bool windowed_part(Val x, const window::Window& w, const Shape& begin, const Shape& end, Val* made) {
    Shape pad, first(x.shape.size(), 0), size = x.shape;
    const size_t axes = x.shape.size() - 2;
    const Shape kernel = axes_of(w, {end[0] - begin[0], end[1] - begin[1]});
    for (size_t k = 0; k < axes; k++) {
      const int64_t from = w.from[k] + begin[k] * w.dilation[k];
      const int64_t past = from + (w.out[k] - 1) * w.stride[k] + (kernel[k] - 1) * w.dilation[k] + 1;   // one past the last place read
      if (past <= 0 || from >= w.in[k]) return false;
      pad.push_back(std::max<int64_t>(0, -from));
      pad.push_back(std::max<int64_t>(0, past - w.in[k]));
      first[2 + k] = std::max<int64_t>(0, from);
      size[2 + k] = (w.in[k] - past >= w.stride[k] ? past : w.in[k]) - first[2 + k];   // (a place more would be an output more)
    }
    if (size != x.shape) x = op("slice_by_size", {{"x", ref(x)}, {"begin", ints(first)}, {"size", ints(size)}}, size, x.t);
    const Shape to = axes_of(w, {w.batch, w.outputs, w.out[0], w.out[1]}), strides = axes_of(w, {w.stride[0], w.stride[1]}), dilations = axes_of(w, {w.dilation[0], w.dilation[1]});
    if (w.kind == window::Window::Max) {
      *made = op("max_pool", {{"x", ref(x)}, {"kernel_sizes", ints(kernel)}, {"strides", ints(strides)}, {"pad_type", text("custom")}, {"pad", ints(pad)}, {"ceil_mode", flag(false)}}, to, x.t);
      return true;
    }
    const Shape ws = axes_of(w, {w.outputs, w.channels / w.groups, end[0] - begin[0], end[1] - begin[1]});
    const auto data = std::make_shared<std::vector<float>>();
    data->reserve(static_cast<size_t>(numel(ws)));
    for (int64_t o = 0; o < ws[0] * ws[1]; o++)
      for (int64_t i = begin[0]; i < end[0]; i++)
        for (int64_t j = begin[1]; j < end[1]; j++) data->push_back(w.weights[static_cast<size_t>((o * w.kernel[0] + i) * w.kernel[1] + j)]);
    const int bits = w.kind == window::Window::Conv && numel(ws) >= 4096 && numel(ws) / ws[0] % 2 == 0 ? opt_.weight_bits : 16;
    const MilType t = bits == 16 ? x.t : kF32;   // (floats, until write_compressed rounds them)
    Val f = elements(ws, t, [data, t] { return floats(t, data->size(), [&](size_t k) { return (*data)[k]; }); });
    nodes_.back().t = f.t = x.t;
    nodes_.back().bits = bits;
    Val y = op("conv", {{"x", ref(x)}, {"weight", ref(f)}, {"strides", ints(strides)}, {"pad_type", text("custom")}, {"pad", ints(pad)}, {"dilations", ints(dilations)}, {"groups", bound(number(kI32, {}, static_cast<double>(w.groups)))}}, to, x.t);
    if (y.t == kF16 && std::max(w.stride[0], w.stride[1]) > 2) {
      // A quotient of a conv with such a stride comes out wrong from the ANE's compiler (macOS 26), unless something it does not see
      // through is between them: a column more, and off again
      Shape more = to, by(2 * to.size(), 0);
      more.back()++;
      by.back() = 1;
      y = op("pad", {{"x", ref(y)}, {"pad", ints(by)}, {"mode", text("constant")}, {"constant_val", bound(number(y.t, {}, 0))}}, more, y.t);
      y = op("slice_by_size", {{"x", ref(y)}, {"begin", ints(Shape(to.size(), 0))}, {"size", ints(to)}}, to, y.t);
    }
    *made = y;
    return true;
  }
  static void spread(window::Window* w) {   // the same kernel without dilation: zeros between its weights
    const int64_t k0 = w->kernel[0], k1 = w->kernel[1], h = (k0 - 1) * w->dilation[0] + 1, l = (k1 - 1) * w->dilation[1] + 1;
    const int64_t n = static_cast<int64_t>(w->weights.size()) / (k0 * k1);
    std::vector<float> to(static_cast<size_t>(n * h * l), 0.0f);
    for (int64_t j = 0; j < n; j++)
      for (int64_t a = 0; a < k0; a++)
        for (int64_t b = 0; b < k1; b++)
          to[static_cast<size_t>((j * h + a * w->dilation[0]) * l + b * w->dilation[1])] = w->weights[static_cast<size_t>((j * k0 + a) * k1 + b)];
    w->weights = std::move(to);
    w->kernel[0] = h;
    w->kernel[1] = l;
    w->dilation[0] = w->dilation[1] = 1;
  }

  Val movement(const UOp* u) {
    const UOp* x = u->src[0];
    window::Slice sl;
    // x[::2] as one operation, not as the Pad, two Reshapes and Shrinks that it is in the graph
    if (u->op == Op::Reshape && x->op == Op::Shrink && x->src[0]->op == Op::Reshape && u->dtype != DType::Bool && window::match_slice(u, &sl)) {
      Val v = full(value(sl.x), ms(sl.x->shape));
      Shape end;
      for (size_t k = 0; k < sl.begin.size(); k++) end.push_back(sl.begin[k] + (sl.count[k] - 1) * sl.stride[k] + 1);
      v = op("slice_by_index", {{"x", ref(v)}, {"begin", ints(sl.begin)}, {"end", ints(end)}, {"stride", ints(sl.stride)}}, sl.count, v.t);
      return reshape(transpose(v, sl.perm), ms(u->shape));
    }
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
        if (v.t == kBool) v = convert(v, fl_);   // (Core ML pads floats only)
        v = op("pad", {{"x", ref(v)}, {"pad", ints(pad)}, {"mode", text("constant")}, {"constant_val", bound(number(v.t, {}, 0))}}, s, v.t);
        return convert(v, mil(u));
      }
      default: refuse(u, "not a movement op");
    }
  }

  // Reductions of Float16. As reduce_max(x) and reduce_sum(x), the ANE's compiler (macOS 26) gives one reduction another's values in
  // 7% of the programs with 4 to 7 of them. -min(-x) and -sum(-x) are exact, and right but for some sets of reductions of two values:
  // for the ANE a sum is a product with ones, which is right for all sets (tests/uop/test_ane.cpp). Not for the CPU, where Core ML
  // adds the terms of a product in Float16: 600 of them are up to 0.1 off. CoreMLModule::build chooses. (docs/notes/uop-coreml.md)
  Val along(const std::string& type, const Val& v, const Shape& axes) {
    Shape s = v.shape;
    for (int64_t a : axes) s[static_cast<size_t>(a)] = 1;
    return op(type, {{"x", ref(v)}, {"axes", ints(axes)}, {"keep_dims", flag(true)}}, s, v.t);
  }
  Val negated(const std::string& type, const Val& v, const Shape& axes) { return times(along(type, times(v, -1), axes), -1); }
  Val sum(Val v, const Shape& axes) {
    const Shape whole = v.shape;
    if (whole.size() == 1) v = reshape(v, {1, whole[0]});
    const size_t r = v.shape.size(), shift = r - whole.size();
    for (size_t i = axes.size(); i-- > 0;) {
      const size_t k = static_cast<size_t>(axes[i]) + shift;
      const int64_t n = v.shape[k];
      if (n >= 8192) { v = negated("reduce_sum", v, {static_cast<int64_t>(k)}); continue; }   // (the compiler refuses such products)
      Shape swap(r);
      for (size_t d = 0; d < r; d++) swap[d] = static_cast<int64_t>(d);
      const bool last = k == r - 1, outer = k + 2 < r;
      if (outer) { std::swap(swap[k], swap[r - 2]); v = transpose(v, swap); }
      Shape ones(r, 1), to = v.shape;
      ones[last ? r - 2 : r - 1] = n;
      to[last ? r - 1 : r - 2] = 1;
      const Val one = constant(v.t, ones, 1);
      v = op("matmul", {{"x", ref(last ? v : one)}, {"y", ref(last ? one : v)}, {"transpose_x", flag(false)}, {"transpose_y", flag(false)}}, to, v.t);
      sums_.insert(v.name);
      if (outer) v = transpose(v, swap);
    }
    return whole.size() == 1 ? reshape(v, {1}) : v;
  }

  // Core ML on the CPU (macOS 26, M4) takes a Float16 maximum or minimum over part of a row only, in the last rows, when the last axes are
  // reduced, have a multiple of 32 elements together, 256 or more, and the program has a matmul and a reshape. Not along the middle axis of
  // [rows, elements, 1], so those axes are reduced as that; reduce() does the others.
  Val max_of_rows(const Val& v, const Shape& axes) {
    size_t from = v.shape.size();
    int64_t n = 1;
    for (; from > 0 && (v.shape[from - 1] == 1 || std::find(axes.begin(), axes.end(), static_cast<int64_t>(from - 1)) != axes.end()); from--) n *= v.shape[from - 1];
    if (n < 256 || n % 32) return v;
    Shape to = v.shape;
    std::fill(to.begin() + static_cast<std::ptrdiff_t>(from), to.end(), 1);
    const int64_t rows = numel(to);
    return reshape(negated("reduce_min", reshape(v, {rows, n, 1}), {1}), to);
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
    Shape axes;
    if (v.t == kF16 && std::any_of(u->arg.begin(), u->arg.end(), [&](int64_t a) { return v.shape[static_cast<size_t>(a)] > 1; })) {
      reductions_++;
      summed_ |= u->op == Op::ReduceSum;
    }
    if (v.t == kF16 && u->op == Op::ReduceMax && !opt_.ane) v = max_of_rows(v, u->arg);
    double copies = 1;   // a sum along a broadcast axis is a product
    for (int64_t a : u->arg) {
      const size_t k = static_cast<size_t>(a);
      if (v.shape[k] > 1) axes.push_back(a);
      else copies *= static_cast<double>(xs[k]);
    }
    if (!axes.empty()) v = v.t != kF16 ? along(u->op == Op::ReduceSum ? "reduce_sum" : "reduce_max", v, axes) : u->op == Op::ReduceMax ? negated("reduce_min", v, axes) : products_ ? sum(v, axes) : negated("reduce_sum", v, axes);
    return u->op == Op::ReduceSum && copies > 1 ? times(v, copies) : v;
  }

  // `n` in `parts` pieces, of multiples of 64 but for the last.
  static std::vector<int64_t> pieces(int64_t n, int64_t parts) {
    const int64_t each = (n + parts - 1) / parts + 63;
    std::vector<int64_t> r;
    for (int64_t left = n; left > 0; left -= r.back()) r.push_back(std::min(left, each / 64 * 64));
    return r;
  }
  // The ANE's compiler refuses some products that sum 8192 elements or more: those are sums of products.
  std::vector<int64_t> split_sum(int64_t k) const {
    if (fl_ != kF16 || k < 8192) return {k};
    return pieces(k, (k + 4095) / 4096);
  }
  // The bits that weights are stored in as the right side of a product.
  int weight_bits(const Val& y) const { return data_.count(view(y).base.name) && numel(y.shape) >= 4096 ? opt_.weight_bits : 16; }
  // The ANE (M4) reads weights at some 60 GB/s, but at 23 GB/s when they are, as stored, within 256 KB of a multiple of 16 MB. With up to 128 rows
  // that is what the product takes, so such weights go in two parts of other sizes, by columns.
  std::vector<int64_t> split_weight(const Val& y, int64_t rows, int64_t n, int64_t k, const std::vector<int64_t>& ks) const {
    const int64_t bits = weight_bits(y);
    auto slow = [](int64_t bytes) {
      const int64_t whole = 16 << 20, near = 256 << 10, over = bytes % whole;
      return bytes > whole / 2 && (over < near || over > whole - near);
    };
    if (fl_ != kF16 || rows > 128 || y.shape.empty() || !data_.count(view(y).base.name) || numel(y.shape) != n * k) return {n};
    auto any_slow = [&](int64_t columns) {
      return std::any_of(ks.begin(), ks.end(), [&](int64_t kk) { return slow(columns * kk * bits / 8); });
    };
    if (any_slow(n))
      for (int64_t first = n / 2 / 64 * 64; first > 0; first -= 64)
        if (!any_slow(first) && !any_slow(n - first)) return {first, n - first};
    return {n};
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
    auto order_of = [&](const Shape& p, const Shape& q) {   // all axes: B, p, q and those of size 1
      Shape perm = B;
      perm.insert(perm.end(), p.begin(), p.end());
      perm.insert(perm.end(), q.begin(), q.end());
      for (size_t k = 0; k < s.size(); k++)
        if (std::find(perm.begin(), perm.end(), static_cast<int64_t>(k)) == perm.end()) perm.push_back(static_cast<int64_t>(k));
      return perm;
    };
    auto operand = [&](const Val& v, const Shape& p, const Shape& q) {   // [B, p, q]
      Shape to{size(p), size(q)};
      if (!B.empty()) to.insert(to.begin(), size(B));
      return reshape(transpose(v, order_of(p, q)), to);
    };
    const int64_t rows = size(M), cols = size(N), depth = size(K);
    Shape zs{rows, cols};
    if (!B.empty()) zs.insert(zs.begin(), size(B));
    const Val a = operand(x, M, K);
    const std::vector<int64_t> ks = split_sum(depth), ns = split_weight(y, rows * (B.empty() ? 1 : size(B)), cols, depth, ks);
    auto product = [&](const Val& p, const Val& q, bool tq, int64_t columns) {
      Shape to = zs;
      to.back() = columns;
      return op("matmul", {{"x", ref(p)}, {"y", ref(q)}, {"transpose_x", flag(false)}, {"transpose_y", flag(tq)}}, to, p.t);
    };
    Val z;
    const int bits = B.empty() && numel(y.shape) == cols * depth && depth % 2 == 0 ? weight_bits(y) : 16;
    if (ks.size() == 1 && ns.size() == 1 && bits == 16) {
      z = product(a, operand(y, K, N), false, cols);
    } else {
      const View w = view(y);
      const auto data = data_.find(w.base.name);
      const bool weights = data != data_.end() && B.empty();
      const Val b = weights ? Val{} : operand(y, K, N);
      const size_t last = zs.size() - 1;
      auto part = [&](const Val& v, size_t axis, int64_t from, int64_t count) {
        if (v.shape[axis] == count) return v;
        Shape begin(v.shape.size(), 0), to = v.shape;
        begin[axis] = from;
        to[axis] = count;
        return op("slice_by_size", {{"x", ref(v)}, {"begin", ints(begin)}, {"size", ints(to)}}, to, v.t);
      };
      // the place of y's element in the weights, as the sum of a place by column and one by row
      auto places = [&](const Shape& axes) {
        const std::vector<size_t> mine = long_axes(y.shape);
        std::vector<int64_t> r{0};
        for (int64_t axis : axes) {
          const size_t of = w.order[static_cast<size_t>(std::find(mine.begin(), mine.end(), static_cast<size_t>(axis)) - mine.begin())];
          int64_t stride = 1;
          for (size_t d = of + 1; d < w.base.shape.size(); d++) stride *= w.base.shape[d];
          std::vector<int64_t> more;
          for (int64_t at : r)
            for (int64_t j = 0; j < s[static_cast<size_t>(axis)]; j++) more.push_back(at + j * stride);
          r = std::move(more);
        }
        return r;
      };
      std::vector<Val> columns;
      const std::vector<int64_t> pn = weights ? places(N) : std::vector<int64_t>{}, pk = weights ? places(K) : std::vector<int64_t>{};
      int64_t n0 = 0;
      for (const int64_t nn : ns) {
        Val total;
        int64_t k0 = 0;
        for (const int64_t kk : ks) {
          const Val ap = part(a, last, k0, kk);
          Val bp;
          if (weights) {
            const Array* from = data->second;
            const std::vector<int64_t> cn(pn.begin() + n0, pn.begin() + n0 + nn), ck(pk.begin() + k0, pk.begin() + k0 + kk);
            const MilType t = bits == 16 ? y.t : kF32;   // (floats, until write_compressed rounds them)
            bp = elements({nn, kk}, t, [from, cn, ck, t] {
              const size_t wide = ck.size();
              return floats(t, cn.size() * wide, [&](size_t j) { return from->data[static_cast<size_t>(cn[j / wide] + ck[j % wide])].f; });
            });
            nodes_.back().t = bp.t = y.t;
            nodes_.back().bits = bits;
          } else {
            bp = part(b, last - 1, k0, kk);   // (columns are split for weights only)
          }
          const Val q = product(ap, bp, weights, nn);
          total = k0 ? binary("add", total, q, q.t) : q;
          k0 += kk;
        }
        columns.push_back(total);
        n0 += nn;
      }
      z = columns.size() == 1 ? columns[0]
                              : op("concat", {{"values", refs(columns)}, {"axis", bound(number(kI32, {}, static_cast<double>(last)))}, {"interleave", flag(false)}}, zs, a.t);
    }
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

CoreMLProgram render_coreml(const std::vector<const UOp*>& roots, const CoreMLOptions& options) {
  Renderer r(options, options.ane);
  CoreMLProgram p = r.run(roots);
  if (!options.ane && r.mixes()) {
    CoreMLProgram q = Renderer(options, true).run(roots);
    if (q.weights != p.weights) throw Error("render_coreml: the two programs have different weights");
    p.ane_model = std::move(q.model);
    p.ane_text = std::move(q.text);
  }
  return p;
}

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

// The ANE's compiler can give one of four reductions another's values. The program that is right there has sums that are imprecise
// anywhere else, so it is used if Core ML plans all its products on the ANE; if not, the reductions of the other one are kept off the ANE.
std::shared_ptr<CoreMLModule> CoreMLModule::build(const CoreMLProgram& p, Units units) {
  if (p.ane_model.empty() || units == Units::CPUOnly || units == Units::CPUAndGPU) return load(p, units);
  auto on = [](const CoreMLModule& m, const std::string& op, bool ane) {   // the operations `op`... planned on the ANE, or elsewhere
    int n = 0;
    for (const Placement& at : m.plan()) n += at.op.find(op) != std::string::npos && (at.device == "ANE") == ane;
    return n;
  };
  const Units without = units == Units::All ? Units::CPUAndGPU : Units::CPUOnly;
  {
    objc::Pool pool;
    if (!framework(nullptr) || !objc::cls("MLComputePlan")) return load(p, without);   // before macOS 14.4 Core ML does not say
  }
  std::shared_ptr<CoreMLModule> m = load(p, units);
  if (on(*m, "reduce_", true) < kMixed) return m;
  CoreMLProgram q = p;
  q.model = p.ane_model;
  q.text = p.ane_text;
  m = load(q, units);
  return on(*m, "matmul", false) == 0 ? m : load(p, without);
}

std::shared_ptr<CoreMLModule> CoreMLModule::load(const CoreMLProgram& p, Units units) {
  std::string why;
  if (!framework(&why)) throw Error("CoreMLModule: " + why);
  objc::Pool pool;
  std::shared_ptr<CoreMLModule> m(new CoreMLModule());
  if (p.ane) throw Error("CoreMLModule: a program rendered with CoreMLOptions::ane is for ANEModule");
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

// Copies between row-major elements of 4 bytes and a multi-array, whose rows may be padded (its strides, in elements). `half`: its
// elements are Float16, the others Float32.
void copy_elements(id array, const Shape& shape, unsigned char* raw, bool half, bool to_array) {
  id st = send(array, "strides");
  unsigned char* base = send<unsigned char*>(array, "dataPointer");
  std::vector<int64_t> stride;
  for (size_t k = 0; k < shape.size(); k++) stride.push_back(send<long>(send(st, "objectAtIndex:", static_cast<unsigned long>(k)), "longValue"));
  const int64_t n = numel(shape);
  std::vector<int64_t> ix(shape.size(), 0);
  for (int64_t i = 0; i < n; i++) {
    int64_t at = 0;
    for (size_t k = 0; k < ix.size(); k++) at += ix[k] * stride[k];
    if (half) {
      float f;
      uint16_t h;
      if (to_array) {
        std::memcpy(&f, raw + 4 * i, 4);
        h = half_of(f);
        std::memcpy(base + 2 * at, &h, 2);
      } else {
        std::memcpy(&h, base + 2 * at, 2);
        f = float_of_half(h);
        std::memcpy(raw + 4 * i, &f, 4);
      }
    } else if (to_array) std::memcpy(base + 4 * at, raw + 4 * i, 4);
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
    const bool half = prog_.half && in.dtype == DType::Float32;
    id arr = send(send(objc::cls("MLMultiArray"), "alloc"), "initWithShape:dataType:error:", shape_of(s), half ? 65552L : in.dtype == DType::Float32 ? 65568L : 131104L, &err);
    if (!arr) throw Error("CoreMLModule: no array for input " + in.name + ": " + objc::error_text(err));
    send(arr, "autorelease");
    std::vector<unsigned char> raw = raw_of(a);
    copy_elements(arr, s, raw.data(), half, true);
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
    const int feature = prog_.features[k];
    id arr = send(send(got, "featureValueForName:", objc::str("out" + std::to_string(feature))), "multiArrayValue");
    if (!arr) throw Error("CoreMLModule: no output " + std::to_string(k));
    std::vector<unsigned char> raw(static_cast<size_t>(numel(o.shape)) * 4);
    const size_t first = static_cast<size_t>(std::find(prog_.features.begin(), prog_.features.end(), feature) - prog_.features.begin());
    copy_elements(arr, ms(prog_.outputs[first].shape), raw.data(), prog_.half && o.dtype == DType::Float32, false);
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
