// WGSL rendering of UOp graphs (see nfcuop_wgsl.hpp).
#include "nfcuop_wgsl.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace nfcuop {
namespace {

constexpr int64_t kWorkgroup = 64;
// A kernel is dispatched in one dimension, and WebGPU's default limit is 65535 workgroups per dimension.
constexpr int64_t kMaxElements = 65535 * kWorkgroup;

// Helper functions a kernel can call; a module includes only the ones its kernels use, so a module that needs none (the
// Float32 add/mul/sum graphs of the golden test) has no prelude.
struct Helper {
  const char* name;
  const char* source;
};
const Helper kHelpers[] = {
    // A NaN test that a compiler cannot fold: x != x may be assumed false, the bits cannot.
    {"nfc_isnan", "fn nfc_isnan(x: f32) -> bool { return (bitcast<u32>(x) & 0x7fffffffu) > 0x7f800000u; }\n"},
    // Max ignoring a NaN operand, as the interpreter's Max (C's fmax): WGSL's max leaves NaN implementation-defined.
    {"nfc_fmax",
     "fn nfc_fmax(a: f32, b: f32) -> f32 {\n"
     "  if (nfc_isnan(a)) { return b; }\n"
     "  if (nfc_isnan(b)) { return a; }\n"
     "  return max(a, b);\n"
     "}\n"},
    // expm1 by Kahan's method: exact for tiny x, and no cancellation near 0.
    {"nfc_expm1",
     "fn nfc_expm1(x: f32) -> f32 {\n"
     "  if (x > 88.0) { return exp(x); }\n"
     "  let u = exp(x);\n"
     "  if (u == 1.0) { return x; }\n"
     "  let um1 = u - 1.0;\n"
     "  if (um1 == -1.0) { return -1.0; }\n"
     "  return um1 * x / log(u);\n"
     "}\n"},
    // log1p by Goldberg's method.
    {"nfc_log1p",
     "fn nfc_log1p(x: f32) -> f32 {\n"
     "  if (x > 1.0e30) { return log(x); }\n"
     "  let u = 1.0 + x;\n"
     "  if (u == 1.0) { return x; }\n"
     "  return log(u) * x / (u - 1.0);\n"
     "}\n"},
    // f32 to i32: truncation toward zero, saturating, NaN to 0 (Scalar::from_double). WGSL's i32(f32) saturates, but its NaN is
    // not defined, and the bounds are written out so the result does not depend on that either.
    {"nfc_f32_to_i32",
     "fn nfc_f32_to_i32(x: f32) -> i32 {\n"
     "  if (nfc_isnan(x)) { return 0i; }\n"
     "  if (x >= 2147483648.0) { return 2147483647i; }\n"
     "  if (x <= -2147483648.0) { return -2147483647i - 1i; }\n"
     "  return i32(x);\n"
     "}\n"},
};

// The helpers each helper calls.
std::vector<std::string> helper_deps(const std::string& h) {
  if (h == "nfc_fmax" || h == "nfc_f32_to_i32") return {"nfc_isnan"};
  return {};
}

// The WGSL element type of a dtype's storage, and of its values in expressions.
const char* storage_type(DType d) {
  switch (d) {
    case DType::Float32: return "f32";
    case DType::Int32: return "i32";
    case DType::Bool: return "u32";  // bool is not host-shareable: 0u or 1u per element
    default: return nullptr;
  }
}

std::string u32(int64_t v) { return std::to_string(v) + "u"; }

// Row-major strides of a shape.
std::vector<int64_t> strides_of(const Shape& s) {
  std::vector<int64_t> st(s.size(), 1);
  for (size_t a = s.size(); a-- > 1;) st[a - 1] = st[a] * s[a];
  return st;
}

// Replaces %0, %1, ... in `tmpl` with the arguments.
std::string subst(const char* tmpl, const std::vector<std::string>& args) {
  std::string out;
  for (const char* p = tmpl; *p; ++p) {
    if (*p == '%' && p[1] >= '0' && p[1] <= '9') {
      out += args.at(static_cast<size_t>(p[1] - '0'));
      ++p;
    } else {
      out += *p;
    }
  }
  return out;
}

class Renderer {
 public:
  explicit Renderer(const UOp* root) : root_(root) {}

  WgslProgram run() {
    prog_.shape = root_->shape;
    order_ = toposort(root_);
    assign_buffers();
    std::string kernels;
    for (const UOp* u : order_) {
      if (u->op == Op::Var || (u->is_const() && u != root_)) continue;
      kernels += kernel(u);
    }
    std::string src;
    for (size_t b = 0; b < prog_.buffers.size(); ++b) {
      const WgslBuffer& buf = prog_.buffers[b];
      src += "@group(0) @binding(" + std::to_string(b) + ") var<storage, " + (buf.input ? "read" : "read_write") +
             "> " + buf.name + ": array<" + buf.type + ">;\n";
    }
    src += "\n";
    for (const Helper& h : kHelpers)
      if (used_.count(h.name)) src += std::string(h.source) + "\n";
    prog_.source = src + kernels;
    prog_.output = buf_of_.at(root_);
    return prog_;
  }

 private:
  const UOp* root_;
  WgslProgram prog_;
  std::vector<const UOp*> order_;
  std::map<const UOp*, size_t> buf_of_;
  std::set<std::string> used_;
  std::vector<size_t> reads_;  // the buffers the kernel being written reads

  [[noreturn]] void refuse(const UOp* u, const std::string& why) {
    throw Error("render_wgsl: " + why + " (node " + std::to_string(u->id) + ", " + name(u->op) + ")");
  }

  void use(const std::string& h) {
    if (!used_.insert(h).second) return;
    for (const std::string& d : helper_deps(h)) use(d);
  }

  void assign_buffers() {
    std::set<std::string> input_names;
    for (const UOp* u : order_) {
      if (!storage_type(u->dtype)) refuse(u, std::string(name(u->dtype)) + " has no WGSL type here (Float32, Int32 and Bool are rendered)");
      if (numel(u->shape) == 0) refuse(u, "an empty tensor has no WGSL buffer");
      if (numel(u->shape) > kMaxElements && !(u->is_const() && u != root_))
        refuse(u, std::to_string(numel(u->shape)) + " elements need more than 65535 workgroups of " + std::to_string(kWorkgroup) +
                      " (one dispatch dimension)");
      if (u->is_const() && u != root_) continue;
      if (u->op == Op::Var) {
        if (!input_names.insert(u->name).second) refuse(u, "two inputs named " + u->name);
        buf_of_[u] = prog_.buffers.size();
        prog_.buffers.push_back({u->name, numel(u->shape), true, storage_type(u->dtype)});
        continue;
      }
      buf_of_[u] = prog_.buffers.size();
      prog_.buffers.push_back({"b" + std::to_string(u->id), numel(u->shape), false, storage_type(u->dtype)});
    }
  }

  // A constant as a WGSL value expression of its dtype.
  std::string literal(const UOp* u) {
    switch (u->dtype) {
      case DType::Bool: return u->value.i ? "true" : "false";
      case DType::Int32:
        if (u->value.i == -2147483648LL) return "(-2147483647i - 1i)";
        return u->value.i < 0 ? "(" + std::to_string(u->value.i) + "i)" : std::to_string(u->value.i) + "i";
      default: break;
    }
    const double v = u->value.f;
    // A WGSL constant expression may not be infinite or NaN. Bits turned into a float at run time pass validation, but a GPU
    // compiler may still fold arithmetic on them as if they were finite (docs/notes/uop-wgsl.md): x * inf gave 0 on one stack.
    if (!std::isfinite(v)) refuse(u, "a non-finite constant has no WGSL literal here");
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.9g", v);
    std::string s = buf;
    if (s.find_first_of(".e") == std::string::npos) s += ".0";
    return v < 0 ? "(" + s + ")" : s;
  }

  // The value expression of element `idx` (a u32 expression) of a node: a buffer read, or the literal of a Const. The buffer
  // becomes a binding of the kernel being written if its code still reads it: a pipeline's automatic layout has only the
  // buffers the code uses, and a bind group must match it.
  std::string read(const UOp* s, const std::string& idx) {
    if (s->is_const()) return literal(s);
    const size_t b = buf_of_.at(s);
    if (std::find(reads_.begin(), reads_.end(), b) == reads_.end()) reads_.push_back(b);
    const std::string e = prog_.buffers[buf_of_.at(s)].name + "[" + idx + "]";
    return s->dtype == DType::Bool ? "(" + e + " != 0u)" : e;
  }

  // The statement storing a value expression of the node's dtype into element `idx` of its buffer.
  std::string store(const UOp* u, const std::string& idx, const std::string& v) {
    const std::string dst = prog_.buffers[buf_of_.at(u)].name + "[" + idx + "]";
    return u->dtype == DType::Bool ? dst + " = select(0u, 1u, " + v + ");\n" : dst + " = " + v + ";\n";
  }

  // The coordinate of output element i along axis a of `shape` (a u32 expression).
  static std::string coord(const Shape& shape, size_t a) {
    std::vector<int64_t> st = strides_of(shape);
    std::string c = st[a] == 1 ? std::string("i") : "(i / " + u32(st[a]) + ")";
    return a == 0 ? c : "(" + c + " % " + u32(shape[a]) + ")";
  }

  // Sum of terms "<expr> * <stride>", skipping zero strides; "0u" when there is none.
  static std::string index_sum(const std::vector<std::pair<std::string, int64_t>>& terms) {
    std::string s;
    for (const auto& [e, st] : terms) {
      if (st == 0) continue;
      s += (s.empty() ? "" : " + ") + (st == 1 ? e : e + " * " + u32(st));
    }
    return s.empty() ? std::string("0u") : s;
  }

  // The expression for an elementwise op on the value expressions `a`, or empty when the op is not rendered for this dtype.
  std::string alu(const UOp* u, const std::vector<std::string>& a) {
    const DType in = u->src[0]->dtype;
    const bool fl = in == DType::Float32, b = in == DType::Bool;
    auto f = [&](const char* t) { return subst(t, a); };
    // A constant shift count of 32 or more, or a constant zero divisor, is a shader-creation error in WGSL even in the branch of
    // a select that is not taken: decide those here.
    if ((u->op == Op::Shl || u->op == Op::Shr) && in == DType::Int32 && u->src[1]->is_const()) {
      const int64_t c = u->src[1]->value.i;
      if (c >= 0 && c < 32) return "(" + a[0] + (u->op == Op::Shl ? " << " : " >> ") + u32(c) + ")";
      return u->op == Op::Shl ? "0i" : f("select(0i, -1i, %0 < 0i)");
    }
    if ((u->op == Op::IDiv || u->op == Op::Mod) && u->src[1]->is_const() && u->src[1]->value.i == 0)
      refuse(u, "integer division by a constant zero");
    switch (u->op) {
      case Op::Neg: return b ? "" : f("(-%0)");
      case Op::Sqrt: return fl ? f("sqrt(%0)") : "";
      case Op::Exp2: return fl ? f("exp2(%0)") : "";
      case Op::Log2: return fl ? f("log2(%0)") : "";
      case Op::Sin: return fl ? f("sin(%0)") : "";
      case Op::Acos: return fl ? f("acos(%0)") : "";
      case Op::Acosh: return fl ? f("acosh(%0)") : "";
      case Op::Asin: return fl ? f("asin(%0)") : "";
      case Op::Asinh: return fl ? f("asinh(%0)") : "";
      case Op::Atan: return fl ? f("atan(%0)") : "";
      case Op::Atanh: return fl ? f("atanh(%0)") : "";
      case Op::Cosh: return fl ? f("cosh(%0)") : "";
      case Op::Sinh: return fl ? f("sinh(%0)") : "";
      case Op::Tan: return fl ? f("tan(%0)") : "";
      case Op::Expm1: return fl ? (use("nfc_expm1"), f("nfc_expm1(%0)")) : "";
      case Op::Log1p: return fl ? (use("nfc_log1p"), f("nfc_log1p(%0)")) : "";
      case Op::Log10: return fl ? f("(log2(%0) * 0.301029995663981f)") : "";
      case Op::Round: return fl ? f("round(%0)") : "";  // WGSL rounds ties to even, as nearbyint does
      case Op::Atan2: return fl ? f("atan2(%0, %1)") : "";
      // i32 +, -, * wrap in WGSL, as the interpreter wraps.
      case Op::Add: return b ? "" : f("(%0 + %1)");
      case Op::Sub: return b ? "" : f("(%0 - %1)");
      case Op::Mul: return b ? "" : f("(%0 * %1)");
      case Op::FDiv: return fl ? f("(%0 / %1)") : "";
      // i32 / and % truncate, and give e1 (so 0 for %) for INT_MIN by -1, as the interpreter does; division by zero is an error
      // in the interpreter and gives e1 here.
      case Op::IDiv: return in == DType::Int32 ? f("(%0 / %1)") : "";
      // Mod as a - (a / b) * b: WGSL defines % as this truncated remainder, but i32 % gave wrong signs on one stack (wgpu
      // on Mesa RADV: -7 % 2 was 1), and the division is right there.
      case Op::Mod: return in == DType::Int32 ? f("(%0 - (%0 / %1) * %1)") : "";
      case Op::Max:
        if (fl) { use("nfc_fmax"); return f("nfc_fmax(%0, %1)"); }
        return b ? "" : f("max(%0, %1)");
      // numpy's shift rule: a count below 0 or at least 32 gives 0 (left) or the sign fill (right); WGSL takes the count mod 32.
      case Op::Shl: return in == DType::Int32 ? f("select(%0 << u32(%1), 0i, %1 < 0i || %1 >= 32i)") : "";
      case Op::Shr:
        return in == DType::Int32 ? f("select(%0 >> u32(%1), select(0i, -1i, %0 < 0i), %1 < 0i || %1 >= 32i)") : "";
      // Float compares test NaN by its bits: a GPU compiler may assume there is no NaN (WGSL allows it), and NaN != 0.0 came
      // out false on one stack.
      case Op::CmpLt:
        if (fl) { use("nfc_isnan"); return f("(%0 < %1 && !nfc_isnan(%0) && !nfc_isnan(%1))"); }
        return b ? f("(!%0 && %1)") : f("(%0 < %1)");
      case Op::CmpNe:
        if (fl) { use("nfc_isnan"); return f("(%0 != %1 || nfc_isnan(%0) || nfc_isnan(%1))"); }
        return f("(%0 != %1)");
      case Op::And: return fl ? "" : b ? f("(%0 && %1)") : f("(%0 & %1)");
      case Op::Or: return fl ? "" : b ? f("(%0 || %1)") : f("(%0 | %1)");
      case Op::Xor: return fl ? "" : b ? f("(%0 != %1)") : f("(%0 ^ %1)");
      case Op::Where: return f("select(%2, %1, %0)");
      case Op::Cast: return cast(in, u->dtype, a[0]);
      default: return "";
    }
  }

  std::string cast(DType from, DType to, const std::string& v) {
    if (from == to) return v;
    switch (to) {
      case DType::Bool:
        if (from == DType::Float32) { use("nfc_isnan"); return "(" + v + " != 0.0 || nfc_isnan(" + v + "))"; }
        return "(" + v + " != 0i)";
      case DType::Int32:
        if (from == DType::Bool) return "select(0i, 1i, " + v + ")";
        use("nfc_f32_to_i32");
        return "nfc_f32_to_i32(" + v + ")";
      case DType::Float32: return from == DType::Bool ? "select(0.0, 1.0, " + v + ")" : "f32(" + v + ")";
      default: return "";
    }
  }

  std::string kernel(const UOp* u) {
    const std::string entry = "k" + std::to_string(u->id);
    const int64_t count = numel(u->shape);
    std::string body;
    reads_.clear();

    if (u->is_const()) {
      body = "  " + store(u, "i", literal(u));
    } else if (is_reduce(u->op)) {
      body = reduce(u);
    } else if (is_movement(u->op)) {
      body = movement(u);
    } else {
      std::vector<std::string> args;
      for (const UOp* s : u->src) args.push_back(read(s, "i"));
      std::string e = alu(u, args);
      if (e.empty()) refuse(u, std::string("not rendered for ") + name(u->src[0]->dtype));
      body = "  " + store(u, "i", e);
    }

    std::string src = "@compute @workgroup_size(" + std::to_string(kWorkgroup) + ")\n";
    src += "fn " + entry + "(@builtin(global_invocation_id) gid: vec3<u32>) {\n";
    src += "  let i = gid.x;\n";
    src += "  if (i >= " + u32(count) + ") { return; }\n";
    src += body;
    src += "}\n\n";

    // An expression can drop an operand it read (a shift by a constant 32 is 0), so bind only what the body still names.
    std::vector<size_t> bindings;
    for (size_t b : reads_)
      if (body.find(prog_.buffers[b].name + "[") != std::string::npos) bindings.push_back(b);
    bindings.push_back(buf_of_.at(u));
    prog_.kernels.push_back({entry, buf_of_.at(u), count, bindings});
    return src;
  }

  // Output coordinates of the non-reduced axes come from i; the reduced axes are loop variables, outermost first, so the loops
  // visit the source in row-major order. The first element of the reduced axes starts the accumulator, as in evaluate_array.
  std::string reduce(const UOp* u) {
    const UOp* x = u->src[0];
    if (x->dtype == DType::Bool) refuse(u, "a Bool reduction is not rendered");
    const Shape& xs = x->shape;
    std::set<int64_t> reduced(u->arg.begin(), u->arg.end());
    std::vector<int64_t> xst = strides_of(xs);
    auto source_index = [&](bool first) {
      std::vector<std::pair<std::string, int64_t>> t;
      for (size_t a = 0; a < xs.size(); ++a) {
        if (!reduced.count(static_cast<int64_t>(a))) t.push_back({coord(u->shape, a), xst[a]});
        else if (!first) t.push_back({"r" + std::to_string(a), xst[a]});
      }
      return index_sum(t);
    };
    std::string loop_open, loop_close, first_test;
    for (size_t a = 0; a < xs.size(); ++a) {
      if (!reduced.count(static_cast<int64_t>(a))) continue;
      std::string r = "r" + std::to_string(a);
      loop_open += "  for (var " + r + ": u32 = 0u; " + r + " < " + u32(xs[a]) + "; " + r + " = " + r + " + 1u) {\n";
      loop_close = "  }\n" + loop_close;
      first_test += (first_test.empty() ? "" : " || ") + r + " != 0u";
    }
    const std::string ty = storage_type(u->dtype);
    std::string v = read(x, "(" + source_index(false) + ")"), step;
    if (u->op == Op::ReduceSum) step = "acc = acc + " + v + ";";
    else if (u->dtype == DType::Float32) { use("nfc_fmax"); step = "acc = nfc_fmax(acc, " + v + ");"; }
    else step = "acc = max(acc, " + v + ");";
    std::string s = "  var acc: " + ty + " = " + read(x, "(" + source_index(true) + ")") + ";\n";
    s += loop_open;
    if (!first_test.empty()) s += "    if (" + first_test + ") { " + step + " }\n";
    s += loop_close;
    s += "  " + store(u, "i", "acc");
    return s;
  }

  // A movement node gathers one source element per output element; Pad writes zero outside the source.
  std::string movement(const UOp* u) {
    const UOp* x = u->src[0];
    const Shape& xs = x->shape;
    const Shape& os = u->shape;
    std::vector<int64_t> xst = strides_of(xs);
    std::vector<std::pair<std::string, int64_t>> t;
    switch (u->op) {
      case Op::Reshape: return "  " + store(u, "i", read(x, "i"));  // row-major order is unchanged
      case Op::Permute:
        for (size_t a = 0; a < os.size(); ++a) t.push_back({coord(os, a), xst[static_cast<size_t>(u->arg[a])]});
        break;
      case Op::Expand:
        for (size_t a = 0; a < os.size(); ++a) t.push_back({coord(os, a), xs[a] == 1 ? 0 : xst[a]});
        break;
      case Op::Shrink:
        for (size_t a = 0; a < os.size(); ++a)
          t.push_back({u->arg[a] ? "(" + coord(os, a) + " + " + u32(u->arg[a]) + ")" : coord(os, a), xst[a]});
        break;
      case Op::Flip: {
        std::set<int64_t> axes(u->arg.begin(), u->arg.end());
        for (size_t a = 0; a < os.size(); ++a)
          t.push_back({axes.count(static_cast<int64_t>(a)) ? "(" + u32(xs[a] - 1) + " - " + coord(os, a) + ")" : coord(os, a),
                       xst[a]});
        break;
      }
      case Op::Pad: {
        std::string inside;
        for (size_t a = 0; a < os.size(); ++a) {
          const int64_t before = u->arg[a];
          if (xs[a] == os[a]) { t.push_back({coord(os, a), xst[a]}); continue; }
          const std::string c = coord(os, a);
          // u32 arithmetic: c - before wraps to a large value when c < before, so one compare tests both ends.
          const std::string sc = before ? "(" + c + " - " + u32(before) + ")" : c;
          inside += (inside.empty() ? "" : " && ") + sc + " < " + u32(xs[a]);
          t.push_back({sc, xst[a]});
        }
        if (inside.empty()) return "  " + store(u, "i", read(x, "(" + index_sum(t) + ")"));
        const std::string zero = u->dtype == DType::Float32 ? "0.0" : u->dtype == DType::Int32 ? "0i" : "false";
        return "  if (" + inside + ") {\n    " + store(u, "i", read(x, "(" + index_sum(t) + ")")) + "  } else {\n    " +
               store(u, "i", zero) + "  }\n";
      }
      default: refuse(u, "not a movement op");
    }
    return "  " + store(u, "i", read(x, "(" + index_sum(t) + ")"));
  }
};

}  // namespace

WgslProgram render_wgsl(const UOp* root) { return Renderer(root).run(); }

}  // namespace nfcuop
