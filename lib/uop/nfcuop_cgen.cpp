// nfcuop C rendering. See nfcuop_cgen.hpp.
#include "nfcuop_cgen.hpp"

#include <dlfcn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "nfcuop_arena.hpp"

namespace nfcuop {

namespace {

// Every intermediate starts at a multiple of this many bytes in the arena (the widest scalar is 8 bytes).
const int64_t kAlign = 16;

// The name of intermediate `t` in the planner. Zero-padded, so that the planner's tie-break by name orders equal sizes in the
// order the kernels write them (an unpadded "10" would sort before "2").
std::string planner_name(size_t t) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%08zu", t);
  return buf;
}

int64_t dtype_bytes(DType d) {
  switch (d) {
    case DType::Bool: case DType::Int8: return 1;
    case DType::Int32: case DType::Float32: return 4;
    case DType::Int64: case DType::Float64: return 8;
  }
  return 8;
}

const char* ctype(DType d) {
  switch (d) {
    case DType::Bool: return "uint8_t";
    case DType::Int32: return "int32_t";
    case DType::Int64: return "int64_t";
    case DType::Float32: return "float";
    case DType::Float64: return "double";
    case DType::Int8: return "int8_t";
  }
  return "?";
}
const char* utype(DType d) { return d == DType::Int64 ? "uint64_t" : "uint32_t"; }  // for wrapping integer arithmetic
const char* sfx(DType d) {
  switch (d) {
    case DType::Bool: return "u8";
    case DType::Int32: return "i32";
    case DType::Int64: return "i64";
    case DType::Float32: return "f32";
    case DType::Float64: return "f64";
    case DType::Int8: return "i8";
  }
  return "?";
}

std::string lit(const Scalar& s) {
  char buf[96];
  switch (s.dtype) {
    case DType::Bool: return s.i ? "((uint8_t)1)" : "((uint8_t)0)";
    case DType::Int32:
      if (s.i == INT32_MIN) return "(-2147483647 - 1)";
      return "((int32_t)" + std::to_string(s.i) + ")";
    case DType::Int8: return "((int8_t)" + std::to_string(s.i) + ")";
    case DType::Int64:
      if (s.i == INT64_MIN) return "(-9223372036854775807LL - 1)";
      return "((int64_t)" + std::to_string(s.i) + "LL)";
    case DType::Float32:
    case DType::Float64: {
      const char* t = s.dtype == DType::Float32 ? "float" : "double";
      if (std::isnan(s.f)) return std::string("((") + t + ")NAN)";
      if (std::isinf(s.f)) return std::string("((") + t + ")" + (s.f < 0 ? "-INFINITY" : "INFINITY") + ")";
      std::snprintf(buf, sizeof buf, "%a", s.f);  // exact: a hexadecimal float
      return std::string("((") + t + ")" + buf + ")";
    }
  }
  return "0";
}

bool atomic(const std::string& e) {
  if (e.empty()) return false;
  for (char c : e) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return false;
  return true;
}

// A dimension in the generated code: an integer (`lit`), or a C expression in the run-time sizes of a dynamic program.
struct Dim {
  bool lit = true;
  int64_t val = 1;     // the size, when lit
  std::string expr;    // the C expression (the decimal when lit)
  bool one() const { return lit && val == 1; }
};

Dim lit_dim(int64_t v) { return Dim{true, v, std::to_string(v)}; }

Dim mul_dim(const Dim& a, const Dim& b) {
  if (a.lit && b.lit) return lit_dim(a.val * b.val);
  if (a.one()) return b;
  if (b.one()) return a;
  return Dim{false, 0, "((" + a.expr + ") * (" + b.expr + "))"};
}

// The row-major strides of a shape.
std::vector<Dim> strides_of(const std::vector<Dim>& d) {
  std::vector<Dim> st(d.size(), lit_dim(1));
  for (size_t k = d.size(); k-- > 1;) st[k - 1] = mul_dim(st[k], d[k]);
  return st;
}

// The number of elements, as a C expression (parenthesized when it is not a literal).
std::string numel_expr(const std::vector<Dim>& d) {
  Dim p = lit_dim(1);
  for (const Dim& x : d) p = mul_dim(p, x);
  return p.lit ? p.expr : "(" + p.expr + ")";
}

// The statements a kernel needs before it stores (index temporaries).
struct KGen {
  std::vector<std::string> stmts;
  int tmp = 0;
  const char* type = "int64_t";   // the index type (int32_t in Hexagon programs)
  std::string bind(const std::string& e) {
    if (atomic(e)) return e;
    std::string n = "t" + std::to_string(tmp++);
    stmts.push_back(std::string("const ") + type + " " + n + " = " + e + ";");
    return n;
  }
};

using Idx = std::vector<std::string>;  // one C expression per dimension; "0" for a dimension of size 1

std::string flat(const Idx& idx, const std::vector<Dim>& dims) {
  std::vector<Dim> st = strides_of(dims);
  std::string out;
  for (size_t k = 0; k < dims.size(); k++) {
    if (dims[k].one() || idx[k] == "0") continue;
    std::string term = st[k].lit && st[k].val == 1 ? idx[k] : "(" + idx[k] + ") * " + (st[k].lit ? st[k].expr : "(" + st[k].expr + ")");
    out += (out.empty() ? "" : " + ") + term;
  }
  return out.empty() ? "0" : out;
}

// the math.h function of a float unary ALU op (the operand is passed as double, the result rounded to the node's dtype)
const char* libm_name(Op op) {
  switch (op) {
    case Op::Sqrt: return "sqrt";
    case Op::Exp2: return "exp2";
    case Op::Log2: return "log2";
    case Op::Sin: return "sin";
    case Op::Acos: return "acos";
    case Op::Acosh: return "acosh";
    case Op::Asin: return "asin";
    case Op::Asinh: return "asinh";
    case Op::Atan: return "atan";
    case Op::Atanh: return "atanh";
    case Op::Cosh: return "cosh";
    case Op::Sinh: return "sinh";
    case Op::Tan: return "tan";
    case Op::Expm1: return "expm1";
    case Op::Log1p: return "log1p";
    case Op::Log10: return "log10";
    case Op::Round: return "nearbyint";
    default: break;
  }
  throw Error(std::string("render_c: no libm function for ") + name(op));
}

// the C expression of a binary ALU op on already rendered operands
std::string alu2(Op op, DType dt, const std::string& a, const std::string& b) {
  const std::string T = ctype(dt);
  const bool fl = is_float(dt);
  switch (op) {
    case Op::Add: case Op::Sub: case Op::Mul: {
      const char* sym = op == Op::Add ? "+" : op == Op::Sub ? "-" : "*";
      if (fl) return "((" + T + ")(" + a + " " + sym + " " + b + "))";
      const std::string U = utype(dt);
      return "((" + T + ")((" + U + ")(" + a + ") " + sym + " (" + U + ")(" + b + ")))";
    }
    case Op::Max:
      return std::string("nfc_max_") + sfx(dt) + "(" + a + ", " + b + ")";
    case Op::FDiv: return "((" + T + ")(" + a + " / " + b + "))";
    case Op::IDiv: return std::string("nfc_idiv_") + sfx(dt) + "(" + a + ", " + b + ")";
    case Op::Mod: return std::string("nfc_mod_") + sfx(dt) + "(" + a + ", " + b + ")";
    case Op::Shl: return std::string("nfc_shl_") + sfx(dt) + "(" + a + ", " + b + ")";
    case Op::Shr: return std::string("nfc_shr_") + sfx(dt) + "(" + a + ", " + b + ")";
    case Op::Atan2: return "((" + T + ")atan2((double)(" + a + "), (double)(" + b + ")))";   // in double, rounded, like the interpreter
    case Op::And: return "((" + T + ")((" + a + ") & (" + b + ")))";
    case Op::Or: return "((" + T + ")((" + a + ") | (" + b + ")))";
    case Op::Xor: return "((" + T + ")((" + a + ") ^ (" + b + ")))";
    default: break;
  }
  throw Error(std::string("render_c: no C for ") + name(op));
}

// The largest size in bytes of an intermediate, given the bounds of its symbols; false when that is not known (a dimension of
// unknown meaning, a symbol without a bound, or a polynomial whose largest value is not known or is below 1). A Wild dimension is its
// concrete size when `concrete_wild` (a program with integer loops, where every size is exact), else it is not known.
bool max_bytes(const UOp* u, const std::map<std::string, int64_t>& bounds, bool concrete_wild, int64_t* out) {
  int64_t n = 1;
  for (size_t k = 0; k < u->sym.size(); k++) {
    const SymDim& s = u->sym[k];
    if (s.kind == SymDim::Unknown) return false;
    if (s.kind == SymDim::Wild && !concrete_wild) return false;
    int64_t d = u->shape[k];
    if (s.kind == SymDim::Sym) {
      auto it = bounds.find(s.sym->name);
      if (it == bounds.end()) return false;
      d = it->second;
    } else if (s.kind == SymDim::Poly) {
      std::optional<int64_t> ub = s.poly.upper_bound(bounds);
      if (!ub || *ub < 1) return false;
      d = *ub;
    }
    if (n > (INT64_MAX / 8) / d) throw Error("render_c: an intermediate would be larger than 2^60 bytes");
    n *= d;
  }
  *out = n * dtype_bytes(u->dtype);
  return true;
}

// The symbol of each dimension of a node for CInput::syms and COutput::syms ("" for an integer or a polynomial).
std::vector<std::string> bare_symbols(const UOp* n) {
  std::vector<std::string> out;
  for (const SymDim& d : n->sym) out.push_back(d.kind == SymDim::Sym ? d.sym->name : std::string());
  return out;
}

// The size of a dimension as a polynomial (a symbol, a polynomial or an integer); nullopt for a Wild or Unknown one.
std::optional<Poly> dim_poly(const SymDim& d, int64_t size) {
  switch (d.kind) {
    case SymDim::Int: return Poly(size);
    case SymDim::Sym: return Poly::Symbol(d.sym->name);
    case SymDim::Poly: return d.poly;
    default: return std::nullopt;
  }
}

// The run-time conditions of a dynamic program (CProgram::checks): every polynomial dimension of the graph is at least 1 and within its
// bound (when its symbols have bounds), and a cut that ends at a polynomial (or at an integer, when its input is one) ends within its
// input dimension. Each condition is named by its text, so a condition shared by several nodes is checked once.
std::vector<CProgram::Check> run_checks(const std::vector<const UOp*>& order, const std::map<std::string, int64_t>& bound) {
  std::vector<CProgram::Check> out;
  std::set<std::string> seen;
  auto add = [&](const Poly& value, const std::string& what) {
    if (seen.insert(what).second) out.push_back(CProgram::Check{value, what});
  };
  for (const UOp* u : order) {
    for (size_t k = 0; k < u->shape.size(); k++) {
      if (u->sym[k].kind != SymDim::Poly) continue;
      const Poly& p = u->sym[k].poly;
      add(p - Poly(1), "dimension " + p.str() + " must be at least 1");
      if (std::optional<int64_t> ub = p.upper_bound(bound))
        add(Poly(*ub) - p, "dimension " + p.str() + " must be at most " + std::to_string(*ub) + ", its bound");
    }
    if (u->op != Op::Shrink) continue;
    const size_t r = u->shape.size();
    for (size_t k = 0; k < r; k++) {
      const SymDim& in = u->src[0]->sym[k];
      const SymDim& res = u->sym[k];
      const int64_t start = u->arg[k], end = u->arg[r + k];
      if (res.kind == SymDim::Int) {   // a literal end: an input that is a polynomial must reach it
        if (in.kind == SymDim::Poly) add(in.poly - Poly(end), "the input dimension " + in.poly.str() + " must reach " + std::to_string(end));
        continue;
      }
      std::optional<Poly> rp = dim_poly(res, u->shape[k]), ip = dim_poly(in, u->src[0]->shape[k]);
      if (!rp || !ip) continue;
      if (start == 0 && *rp == *ip) continue;   // the whole dimension
      const Poly e = *rp + Poly(start);
      add(*ip - e, "the cut ends at " + e.str() + ", past the input dimension " + ip->str());
    }
  }
  return out;
}

// Thrown by the code generator when a dynamic program needs a dimension that is not known; render_c then renders the graph with
// integer loops.
struct Fallback {};

// Thrown while a Hexagon loop nest is tried in vectors and something in it has no vector form; the loop nest is then scalar.
struct NoVector {};

// The lanes of one HVX vector of int32 (128 bytes).
const int64_t kLanes = 32;

// A vector expression of a Hexagon loop nest: 32 lanes of int32, or of a Bool held as a mask (-1 true, 0 false).
struct VExpr {
  std::string e;
  bool mask = false;
};

class Renderer {
 public:
  explicit Renderer(bool dynamic_allowed, bool profile = false, bool hexagon = false)
      : dyn_requested_(dynamic_allowed), profile_(profile), hex_(hexagon), ix_(hexagon ? "int32_t" : "int64_t") {}
  CProgram run(const std::vector<const UOp*>& roots);

 private:
  std::vector<const UOp*> order_;
  std::unordered_map<const UOp*, int> uses_;
  std::unordered_set<const UOp*> real_;
  std::unordered_map<const UOp*, std::string> buf_;   // realized node -> C pointer name
  std::map<std::string, int> in_index_;
  std::vector<CInput> inputs_;
  std::ostringstream body_;
  CProgram prog_;
  bool dyn_requested_;
  bool profile_;
  bool hex_;                                          // a Hexagon program (render_hexagon)
  const char* ix_;                                    // the type of loop and index variables
  bool dyn_ = false;                                  // the loops are written in the run-time sizes
  std::map<std::string, int> sym_index_;              // symbol -> its index in `sizes` (dynamic programs)
  // The kernels (loop nests) are numbered in the order they are generated: def_ is the kernel that writes a realized node,
  // last_read_ the last kernel that loads it.
  int cur_kernel_ = 0;
  std::unordered_map<const UOp*, int> def_, last_read_;

  bool cheap(const UOp* n) const {
    if (n->op == Op::Const || n->op == Op::Var) return true;
    if (is_movement(n->op)) return real_.count(n->src[0]) || cheap(n->src[0]);
    return false;
  }
  // The size of axis k of a node: an integer, or the run-time size of its symbol. Throws Fallback when it is not known.
  Dim dim(const UOp* n, size_t k) const;
  std::vector<Dim> dims(const UOp* n) const;
  std::vector<Poly> dims_exprs(const UOp* n) const;   // each dimension as a polynomial (dynamic programs)
  std::string poly_c(const Poly& p) const;            // a polynomial in the sizes, as a C expression
  std::string elem(const UOp* n, const Idx& idx, KGen& g);
  std::string elem_op(const UOp* n, const Idx& idx, KGen& g);
  std::string movement(const UOp* n, const Idx& idx, KGen& g);
  Idx src_index(const UOp* n, const Idx& idx, KGen& g, std::string* pad_cond);
  std::string cast(const UOp* n, const std::string& a);
  void kernel(const UOp* n, const std::string& out, const char* ctype_name);
  void point(const UOp* n, const std::string& out, const Idx& idx, const std::vector<Dim>& dn, int depth);
  KGen kgen() const { KGen g; g.type = ix_; return g; }
  // Hexagon vectors: `coef` says, for each dimension of n, whether its index advances with the lane (1) or not (0).
  VExpr vexpr(const UOp* n, const Idx& idx, const std::vector<int>& coef, KGen& g);
  VExpr vexpr_op(const UOp* n, const Idx& idx, const std::vector<int>& coef, KGen& g);
  std::vector<int> src_coef(const UOp* n, const std::vector<int>& coef) const;
};

Dim Renderer::dim(const UOp* n, size_t k) const {
  if (!dyn_) return lit_dim(n->shape[k]);
  const SymDim& d = n->sym[k];
  switch (d.kind) {
    case SymDim::Int: return lit_dim(n->shape[k]);
    case SymDim::Sym: return Dim{false, 0, "nfc_sz" + std::to_string(sym_index_.at(d.sym->name))};
    case SymDim::Poly: return Dim{false, 0, poly_c(d.poly)};
    default: throw Fallback{};
  }
}

std::string Renderer::poly_c(const Poly& p) const {
  // the terms with symbols first, then the constant: "(2 * nfc_sz0 - 1)"
  std::vector<const std::pair<const std::vector<std::string>, int64_t>*> terms;
  for (const auto& term : p.terms()) if (!term.first.empty()) terms.push_back(&term);
  for (const auto& term : p.terms()) if (term.first.empty()) terms.push_back(&term);
  std::string out;
  for (const auto* term : terms) {
    const int64_t c = term->second;
    std::string t;
    for (const std::string& name : term->first) t += (t.empty() ? "" : " * ") + std::string("nfc_sz") + std::to_string(sym_index_.at(name));
    const int64_t mag = c < 0 ? -c : c;
    if (t.empty()) t = std::to_string(mag);
    else if (mag != 1) t = std::to_string(mag) + " * " + t;
    if (out.empty()) out = (c < 0 ? "-" : "") + t;
    else out += (c < 0 ? " - " : " + ") + t;
  }
  return "(" + out + ")";
}

std::vector<Dim> Renderer::dims(const UOp* n) const {
  std::vector<Dim> d;
  for (size_t k = 0; k < n->shape.size(); k++) d.push_back(dim(n, k));
  return d;
}

std::vector<Poly> Renderer::dims_exprs(const UOp* n) const {
  (void)dims(n);   // throws Fallback when a dimension is not known
  std::vector<Poly> out;
  for (size_t k = 0; k < n->shape.size(); k++) {
    const SymDim& d = n->sym[k];
    out.push_back(d.kind == SymDim::Sym ? Poly::Symbol(d.sym->name) : d.kind == SymDim::Poly ? d.poly : Poly(n->shape[k]));
  }
  return out;
}

std::string Renderer::cast(const UOp* n, const std::string& a) {
  const DType to = n->dtype, from = n->src[0]->dtype;
  const std::string T = ctype(to);
  if (to == from) return a;
  if (to == DType::Bool) return "((uint8_t)((" + a + ") != 0))";
  if (is_float(from)) {
    if (to == DType::Int32) return "nfc_f2i32((double)(" + a + "))";
    if (to == DType::Int64) return "nfc_f2i64((double)(" + a + "))";
    if (to == DType::Int8) return "nfc_f2i8((double)(" + a + "))";
    return "((" + T + ")(" + a + "))";
  }
  if (to == DType::Int32 && from == DType::Int64) return "nfc_wrap32(" + a + ")";
  if (to == DType::Int8 && from != DType::Bool) return "nfc_wrap8(" + a + ")";
  return "((" + T + ")(" + a + "))";
}

std::string Renderer::elem(const UOp* n, const Idx& idx, KGen& g) {
  if (real_.count(n)) {
    last_read_[n] = cur_kernel_;   // kernels are generated in order, so this is the last one that reads n
    return buf_.at(n) + "[" + flat(idx, dims(n)) + "]";
  }
  return elem_op(n, idx, g);
}

// The index of n's source at index `idx` of n (a movement op). For Pad, *pad_cond is the C condition that the index is inside the
// source ("" for another op).
Idx Renderer::src_index(const UOp* n, const Idx& idx, KGen& g, std::string* pad_cond) {
  const UOp* src = n->src[0];
  const size_t r = src->shape.size();
  Idx s(r, "0");
  switch (n->op) {
    case Op::Reshape: {
      const std::vector<Dim> dn = dims(n), ds = dims(src);
      bool same = true;
      for (const Dim& d : dn) same = same && d.lit;
      for (const Dim& d : ds) same = same && d.lit;
      std::vector<std::pair<size_t, int64_t>> a, b;  // the dimensions above 1, in order
      for (size_t k = 0; k < n->shape.size(); k++) if (n->shape[k] > 1) a.push_back({k, n->shape[k]});
      for (size_t k = 0; k < r; k++) if (src->shape[k] > 1) b.push_back({k, src->shape[k]});
      same = same && a.size() == b.size();
      for (size_t k = 0; same && k < a.size(); k++) same = a[k].second == b[k].second;
      if (same) {  // only size-1 dimensions came or went: indices carry over
        for (size_t k = 0; k < a.size(); k++) s[b[k].first] = idx[a[k].first];
      } else {
        std::string f = g.bind(flat(idx, dn));
        std::vector<Dim> st = strides_of(ds);
        for (size_t k = 0; k < r; k++) {
          if (ds[k].one()) continue;
          std::string e = "(" + f + " / " + st[k].expr + ")";
          if (k > 0) e = "(" + e + " % " + ds[k].expr + ")";
          s[k] = g.bind(e);
        }
      }
      break;
    }
    case Op::Permute:
      for (size_t k = 0; k < r; k++) s[static_cast<size_t>(n->arg[k])] = idx[k];
      break;
    case Op::Expand:
      for (size_t k = 0; k < r; k++) s[k] = dim(src, k).one() ? "0" : idx[k];
      break;
    case Op::Shrink:
      for (size_t k = 0; k < r; k++) s[k] = n->arg[k] == 0 ? idx[k] : g.bind("(" + idx[k] + " + " + std::to_string(n->arg[k]) + ")");
      break;
    case Op::Flip:
      s = idx;
      for (int64_t ax : n->arg) {
        const Dim d = dim(src, static_cast<size_t>(ax));
        if (!(d.lit && d.val <= 1))   // a size-1 dimension is not reversed
          s[static_cast<size_t>(ax)] = g.bind("(" + (d.lit ? std::to_string(d.val - 1) : "(" + d.expr + " - 1)") + " - " + idx[ax] + ")");
      }
      break;
    case Op::Pad: {
      std::string cond;
      for (size_t k = 0; k < r; k++) {
        int64_t before = n->arg[k], after = n->arg[r + k];
        if (before == 0 && after == 0) { s[k] = idx[k]; continue; }
        const Dim d = dim(src, k);
        const std::string upper = d.lit ? std::to_string(before + d.val) : "(" + d.expr + " + " + std::to_string(before) + ")";
        std::string c = "(" + idx[k] + " >= " + std::to_string(before) + " && " + idx[k] + " < " + upper + ")";
        cond += (cond.empty() ? "" : " && ") + c;
        s[k] = before == 0 ? idx[k] : g.bind("(" + idx[k] + " - " + std::to_string(before) + ")");
      }
      *pad_cond = cond;
      break;
    }
    default: break;
  }
  return s;
}

std::string Renderer::movement(const UOp* n, const Idx& idx, KGen& g) {
  std::string cond;
  const Idx s = src_index(n, idx, g, &cond);
  if (n->op == Op::Pad) return "((" + cond + ") ? " + elem(n->src[0], s, g) + " : " + lit(Scalar::from_int(n->dtype, 0)) + ")";
  return elem(n->src[0], s, g);
}

std::string Renderer::elem_op(const UOp* n, const Idx& idx, KGen& g) {
  const DType dt = n->dtype;
  const std::string T = ctype(dt);
  if (n->op == Op::Const) return lit(n->value);
  if (n->op == Op::Var) return "in_" + std::to_string(in_index_.at(n->name)) + "[" + flat(idx, dims(n)) + "]";
  if (is_movement(n->op)) return movement(n, idx, g);
  if (is_reduce(n->op)) throw Error("render_c: a reduction must be materialized");
  auto S = [&](size_t k) { return elem(n->src[k], idx, g); };
  switch (n->op) {
    case Op::Neg:
      if (is_float(dt)) return "((" + T + ")(-" + S(0) + "))";
      return "((" + T + ")((" + utype(dt) + ")0 - (" + utype(dt) + ")(" + S(0) + ")))";
    case Op::Sqrt: case Op::Exp2: case Op::Log2: case Op::Sin:
    case Op::Acos: case Op::Acosh: case Op::Asin: case Op::Asinh: case Op::Atan: case Op::Atanh: case Op::Cosh: case Op::Sinh:
    case Op::Tan: case Op::Expm1: case Op::Log1p: case Op::Log10: case Op::Round: {
      if (hex_ && n->op == Op::Sqrt) return "((" + T + ")nfc_sqrt((double)(" + S(0) + ")))";   // the Hexagon helper, correctly rounded
      if (hex_) throw Error(std::string("render_hexagon: ") + name(n->op) + " needs libm, which a freestanding Hexagon program does not have");
      const char* f = libm_name(n->op);
      return "((" + T + ")" + f + "((double)(" + S(0) + ")))";  // in double, rounded, like the interpreter
    }
    case Op::CmpLt: { std::string a = S(0), b = S(1); return "((uint8_t)((" + a + ") < (" + b + ")))"; }
    case Op::CmpNe: { std::string a = S(0), b = S(1); return "((uint8_t)((" + a + ") != (" + b + ")))"; }
    case Op::Where: { std::string c = S(0), a = S(1), b = S(2); return "((" + c + ") ? (" + a + ") : (" + b + "))"; }
    case Op::Cast: return cast(n, S(0));
    default: {
      if (hex_ && n->op == Op::Atan2) throw Error("render_hexagon: Atan2 needs libm, which a freestanding Hexagon program does not have");
      std::string a = S(0), b = S(1);
      return alu2(n->op, n->src[0]->dtype, a, b);
    }
  }
}

// The index of a reduction's source at index `idx` of the reduction: each reduced axis is its loop variable `r<axis>` (or 0 when the
// source has size 1 there). `loops` gets the reduced axes that have a loop, in order.
static Idx reduce_index(const UOp* n, const Idx& idx, const std::vector<Dim>& ds, std::vector<size_t>* loops) {
  Idx sidx = idx;
  for (int64_t ax : n->arg) {
    const size_t a = static_cast<size_t>(ax);
    const bool one = ds[a].lit && ds[a].val <= 1;
    sidx[a] = one ? "0" : "r" + std::to_string(ax);
    if (!one) loops->push_back(a);
  }
  return sidx;
}

// ---- Hexagon vectors ----
//
// A loop nest is tried in vectors along its innermost output dimension L: the lane l of a vector at loop position j computes the
// element at j + l. Every index expression is written at the vector's first lane (j), and `coef` follows, for each dimension of the
// node being rendered, whether its index advances with the lane. A load whose flat offset advances by one element per lane is a
// vector load at the first lane's offset; one that does not advance is a splat. Anything else (a stride other than 0 or 1, a lane
// that crosses a reshaped dimension, a flip or a pad along the lanes, an operation or dtype without a vector form) throws
// NoVector, and the loop nest stays scalar.

std::vector<int> Renderer::src_coef(const UOp* n, const std::vector<int>& coef) const {
  const UOp* src = n->src[0];
  const size_t r = src->shape.size();
  std::vector<int> c(r, 0);
  bool any = false;
  for (int x : coef) any = any || x != 0;
  if (!any) return c;
  switch (n->op) {
    case Op::Reshape: {
      std::vector<std::pair<size_t, int64_t>> a, b;   // as src_index: the dimensions above 1
      for (size_t k = 0; k < n->shape.size(); k++) if (n->shape[k] > 1) a.push_back({k, n->shape[k]});
      for (size_t k = 0; k < r; k++) if (src->shape[k] > 1) b.push_back({k, src->shape[k]});
      bool same = a.size() == b.size();
      for (size_t k = 0; same && k < a.size(); k++) same = a[k].second == b[k].second;
      if (same) {
        for (size_t k = 0; k < a.size(); k++) c[b[k].first] = coef[a[k].first];
        return c;
      }
      // The flat index is F * N + j with N the size of the last dimension. When the source's last dimension also has N elements,
      // its index is j and every other index of the source is a function of F alone, so a run of lanes within one row stays in it.
      const size_t last = n->shape.size() - 1;
      for (size_t k = 0; k < last; k++) if (coef[k]) throw NoVector{};
      if (r == 0 || src->shape[r - 1] != n->shape[last]) throw NoVector{};
      c[r - 1] = 1;
      return c;
    }
    case Op::Permute:
      for (size_t k = 0; k < r; k++) c[static_cast<size_t>(n->arg[k])] = coef[k];
      return c;
    case Op::Expand:
      for (size_t k = 0; k < r; k++) c[k] = src->shape[k] == 1 ? 0 : coef[k];
      return c;
    case Op::Shrink:
      return coef;
    case Op::Flip:
      for (int64_t ax : n->arg)
        if (coef[static_cast<size_t>(ax)] && src->shape[static_cast<size_t>(ax)] > 1) throw NoVector{};
      return coef;
    case Op::Pad:
      for (size_t k = 0; k < r; k++)
        if ((n->arg[k] != 0 || n->arg[r + k] != 0) && coef[k]) throw NoVector{};
      return coef;
    default: break;
  }
  throw NoVector{};
}

VExpr Renderer::vexpr(const UOp* n, const Idx& idx, const std::vector<int>& coef, KGen& g) {
  if (!real_.count(n)) return vexpr_op(n, idx, coef, g);
  if (n->dtype != DType::Int32) throw NoVector{};
  const std::vector<Dim> d = dims(n);
  const std::vector<Dim> st = strides_of(d);
  int64_t step = 0;
  for (size_t k = 0; k < d.size(); k++) if (coef[k] && !d[k].one()) step += st[k].val;
  if (step != 0 && step != 1) throw NoVector{};
  last_read_[n] = cur_kernel_;
  const std::string at = buf_.at(n) + "[" + flat(idx, d) + "]";
  return VExpr{step ? "nfc_vld(&" + at + ")" : "nfc_vsplat(" + at + ")", false};
}

VExpr Renderer::vexpr_op(const UOp* n, const Idx& idx, const std::vector<int>& coef, KGen& g) {
  const DType dt = n->dtype;
  if (n->op == Op::Const) {
    if (dt == DType::Int32) return VExpr{"nfc_vsplat(" + lit(n->value) + ")", false};
    if (dt == DType::Bool) return VExpr{n->value.i ? "nfc_vsplat(-1)" : "nfc_vsplat(0)", true};
    throw NoVector{};
  }
  if (n->op == Op::Var) {
    if (dt != DType::Int32) throw NoVector{};
    const std::vector<Dim> d = dims(n);
    const std::vector<Dim> st = strides_of(d);
    int64_t step = 0;
    for (size_t k = 0; k < d.size(); k++) if (coef[k] && !d[k].one()) step += st[k].val;
    if (step != 0 && step != 1) throw NoVector{};
    const std::string at = "in_" + std::to_string(in_index_.at(n->name)) + "[" + flat(idx, d) + "]";
    return VExpr{step ? "nfc_vld(&" + at + ")" : "nfc_vsplat(" + at + ")", false};
  }
  if (is_movement(n->op)) {
    const std::vector<int> sc = src_coef(n, coef);
    std::string cond;
    const Idx s = src_index(n, idx, g, &cond);
    VExpr v = vexpr(n->src[0], s, sc, g);
    if (n->op == Op::Pad) v.e = "((" + cond + ") ? " + v.e + " : nfc_vsplat(0))";   // the condition does not change along the lanes
    return v;
  }
  if (is_reduce(n->op)) throw NoVector{};
  auto V = [&](size_t k) { return vexpr(n->src[k], idx, coef, g); };
  auto ints = [&](size_t k) {   // an Int32 operand
    if (n->src[k]->dtype != DType::Int32) throw NoVector{};
    VExpr v = V(k);
    if (v.mask) throw NoVector{};
    return v.e;
  };
  auto mask = [&](size_t k) {   // a Bool operand, as a mask
    if (n->src[k]->dtype != DType::Bool) throw NoVector{};
    VExpr v = V(k);
    if (!v.mask) throw NoVector{};
    return v.e;
  };
  auto call2 = [](const char* f, const std::string& a, const std::string& b) { return std::string(f) + "(" + a + ", " + b + ")"; };
  if (dt == DType::Int32) {
    switch (n->op) {
      case Op::Neg: return VExpr{"nfc_vneg(" + ints(0) + ")", false};
      case Op::Add: { std::string a = ints(0), b = ints(1); return VExpr{call2("nfc_vadd", a, b), false}; }
      case Op::Sub: { std::string a = ints(0), b = ints(1); return VExpr{call2("nfc_vsub", a, b), false}; }
      case Op::Mul: { std::string a = ints(0), b = ints(1); return VExpr{call2("nfc_vmul", a, b), false}; }
      case Op::Max: { std::string a = ints(0), b = ints(1); return VExpr{call2("nfc_vmax", a, b), false}; }
      case Op::And: { std::string a = ints(0), b = ints(1); return VExpr{"(" + a + " & " + b + ")", false}; }
      case Op::Or: { std::string a = ints(0), b = ints(1); return VExpr{"(" + a + " | " + b + ")", false}; }
      case Op::Xor: { std::string a = ints(0), b = ints(1); return VExpr{"(" + a + " ^ " + b + ")", false}; }
      case Op::Where: { std::string c = mask(0), a = ints(1), b = ints(2); return VExpr{"nfc_vsel(" + c + ", " + a + ", " + b + ")", false}; }
      case Op::Cast:
        if (n->src[0]->dtype == DType::Int32) return VExpr{ints(0), false};
        if (n->src[0]->dtype == DType::Bool) return VExpr{"nfc_vneg(" + mask(0) + ")", false};   // -1/0 -> 1/0
        throw NoVector{};
      default: throw NoVector{};
    }
  }
  if (dt == DType::Bool) {
    switch (n->op) {
      case Op::CmpLt: { std::string a = ints(0), b = ints(1); return VExpr{call2("nfc_vlt", a, b), true}; }
      case Op::CmpNe: { std::string a = ints(0), b = ints(1); return VExpr{call2("nfc_vne", a, b), true}; }
      case Op::And: { std::string a = mask(0), b = mask(1); return VExpr{"(" + a + " & " + b + ")", true}; }
      case Op::Or: { std::string a = mask(0), b = mask(1); return VExpr{"(" + a + " | " + b + ")", true}; }
      case Op::Xor: { std::string a = mask(0), b = mask(1); return VExpr{"(" + a + " ^ " + b + ")", true}; }
      case Op::Where: { std::string c = mask(0), a = mask(1), b = mask(2); return VExpr{"nfc_vsel(" + c + ", " + a + ", " + b + ")", true}; }
      case Op::Cast:
        if (n->src[0]->dtype == DType::Int32) return VExpr{call2("nfc_vne", ints(0), "nfc_vsplat(0)"), true};
        throw NoVector{};
      default: throw NoVector{};
    }
  }
  throw NoVector{};
}

// The code of one element of n at index `idx` (inside the loops of its kernel).
void Renderer::point(const UOp* n, const std::string& out, const Idx& idx, const std::vector<Dim>& dn, int depth) {
  std::ostringstream& o = body_;
  auto pad = [&](int d) { return std::string(static_cast<size_t>(d) * 2, ' '); };
  const std::string store = out + "[" + flat(idx, dn) + "]";
  if (!is_reduce(n->op)) {
    KGen g = kgen();
    std::string v = elem_op(n, idx, g);
    for (const std::string& s : g.stmts) o << pad(depth) << s << "\n";
    o << pad(depth) << store << " = " << v << ";\n";
    return;
  }
  const UOp* src = n->src[0];
  const std::vector<Dim> ds = dims(src);
  const std::string T = ctype(n->dtype);
  std::vector<size_t> loops;
  const Idx sidx = reduce_index(n, idx, ds, &loops);
  KGen g = kgen();
  std::string v = elem(src, sidx, g);
  o << pad(depth) << "{ " << T << " acc = 0; int first = 1;\n";
  int d2 = depth + 1;
  for (size_t ax : loops) o << pad(d2++) << "for (" << ix_ << " r" << ax << " = 0; r" << ax << " < " << ds[ax].expr << "; r" << ax << "++) {\n";
  for (const std::string& s : g.stmts) o << pad(d2) << s << "\n";
  o << pad(d2) << T << " v = " << v << ";\n";
  o << pad(d2) << "if (first) { acc = v; first = 0; } else acc = "
    << alu2(n->op == Op::ReduceSum ? Op::Add : Op::Max, n->dtype, "acc", "v") << ";\n";
  for (size_t k = 0; k < loops.size(); k++) o << pad(--d2) << "}\n";
  o << pad(depth) << store << " = acc; }\n";
}

void Renderer::kernel(const UOp* n, const std::string& out, const char*) {
  const Shape& shape = n->shape;
  const std::vector<Dim> dn = dims(n);
  std::ostringstream& o = body_;
  cur_kernel_ = prog_.kernels;
  def_[n] = cur_kernel_;
  std::string kname = std::string(name(n->op)) + " " + name(n->dtype) + to_string(shape);
  const size_t R = shape.size();
  Idx idx(R, "0");
  for (size_t k = 0; k < R; k++) if (!dn[k].one()) idx[k] = "i" + std::to_string(k);
  // Hexagon: the innermost dimension in vectors, when every part of the loop nest has a vector form
  const size_t L = R ? R - 1 : 0;
  bool vec = false;
  KGen vg = kgen();
  std::string vval;
  std::vector<size_t> vloops;   // the loops of a vector reduction
  Idx vidx = idx;
  if (hex_ && R > 0 && n->dtype == DType::Int32 && dn[L].lit && dn[L].val >= kLanes &&
      !(is_reduce(n->op) && std::find(n->arg.begin(), n->arg.end(), static_cast<int64_t>(L)) != n->arg.end())) {
    vidx[L] = "j";
    std::vector<int> coef(R, 0);
    coef[L] = 1;
    try {
      VExpr v = is_reduce(n->op) ? vexpr(n->src[0], reduce_index(n, vidx, dims(n->src[0]), &vloops), coef, vg) : vexpr_op(n, vidx, coef, vg);
      if (v.mask) throw NoVector{};
      vval = v.e;
      vec = true;
    } catch (const NoVector&) {
    }
  }
  if (vec) kname += " [hvx]";
  prog_.kernel_names.push_back(kname);
  if (profile_) o << "  nfc_prof_b[" << cur_kernel_ << "] = nfc_now_us();\n";
  o << "  { /* " << kname << " */\n";
  int depth = 2;
  auto pad = [&](int d) { return std::string(static_cast<size_t>(d) * 2, ' '); };
  for (size_t k = 0; k < R; k++) {
    if (dn[k].one() || (vec && k == L)) continue;
    o << pad(depth++) << "for (" << ix_ << " " << idx[k] << " = 0; " << idx[k] << " < " << dn[k].expr << "; " << idx[k] << "++) {\n";
  }
  if (vec) {
    prog_.vector_kernels++;
    const std::string N = dn[L].expr;
    const std::string vstore = "&" + out + "[" + flat(vidx, dn) + "]";
    o << pad(depth) << ix_ << " j = 0;\n";
    o << pad(depth) << "for (; j + " << kLanes << " <= " << N << "; j += " << kLanes << ") {\n";
    if (!is_reduce(n->op)) {
      for (const std::string& s : vg.stmts) o << pad(depth + 1) << s << "\n";
      o << pad(depth + 1) << "nfc_vst(" << vstore << ", " << vval << ");\n";
    } else {
      // Int32 sums wrap and maxima do not depend on the order, so starting from 0 (or INT32_MIN) and adding lane-wise is the
      // interpreter's value bit for bit.
      const std::vector<Dim> ds = dims(n->src[0]);
      o << pad(depth + 1) << "nfc_vi32 vacc = nfc_vsplat(" << (n->op == Op::ReduceSum ? "0" : "INT32_MIN") << ");\n";
      int d2 = depth + 1;
      for (size_t ax : vloops) o << pad(d2++) << "for (" << ix_ << " r" << ax << " = 0; r" << ax << " < " << ds[ax].expr << "; r" << ax << "++) {\n";
      for (const std::string& s : vg.stmts) o << pad(d2) << s << "\n";
      o << pad(d2) << "vacc = " << (n->op == Op::ReduceSum ? "nfc_vadd" : "nfc_vmax") << "(vacc, " << vval << ");\n";
      for (size_t k = 0; k < vloops.size(); k++) o << pad(--d2) << "}\n";
      o << pad(depth + 1) << "nfc_vst(" << vstore << ", vacc);\n";
    }
    o << pad(depth) << "}\n";
    o << pad(depth) << "for (; j < " << N << "; j++) {\n";   // the scalar tail
    point(n, out, vidx, dn, depth + 1);
    o << pad(depth) << "}\n";
  } else {
    point(n, out, idx, dn, depth);
  }
  for (size_t k = 0; k < R; k++) if (!dn[k].one() && !(vec && k == L)) o << pad(--depth) << "}\n";
  o << "  }\n";
  if (profile_) o << "  nfc_prof_e[" << cur_kernel_ << "] = nfc_now_us();\n";
  prog_.kernels++;
}

CProgram Renderer::run(const std::vector<const UOp*>& roots) {
  if (roots.empty()) throw Error("render_c: no outputs");
  // the nodes, sources first, each once
  std::unordered_set<const UOp*> seen;
  for (const UOp* r : roots)
    for (const UOp* u : toposort(r))
      if (seen.insert(u).second) order_.push_back(u);
  for (const UOp* u : order_) for (const UOp* s : u->src) uses_[s]++;
  if (hex_)   // the indices are int32_t
    for (const UOp* u : order_)
      if (numel(u->shape) > INT32_MAX) throw Error("render_hexagon: " + to_string(u->shape) + " has more than 2^31 - 1 elements");
  std::unordered_set<const UOp*> is_root(roots.begin(), roots.end());
  for (const UOp* r : roots) uses_[r]++;
  // inputs
  std::map<std::string, const UOp*> vars;
  for (const UOp* u : order_)
    if (u->op == Op::Var) {
      auto it = vars.find(u->name);
      if (it != vars.end() && it->second != u) throw Error("render_c: two variables named " + u->name + " differ in dtype or shape");
      vars[u->name] = u;
    }
  for (const auto& kv : vars) {
    in_index_[kv.first] = static_cast<int>(inputs_.size());
    inputs_.push_back(CInput{kv.first, kv.second->dtype, kv.second->shape, {}, {}});
  }
  // The symbols of the graph (stage 7): the size of each wherever it names a dimension (a symbol, or a symbol of a polynomial), which must
  // agree, and its bound.
  std::map<std::string, int64_t> size, bound;
  std::set<std::string> fed;    // the symbols that an input names as a dimension: their sizes come from the feeds
  std::set<std::string> used;   // every symbol that a dimension of the graph names
  for (const UOp* u : order_) {
    for (size_t k = 0; k < u->sym.size(); k++) {
      if (u->sym[k].kind == SymDim::Poly)
        for (const std::string& name : u->sym[k].poly.symbols()) used.insert(name);
      if (u->sym[k].kind != SymDim::Sym) continue;
      const std::string& name = u->sym[k].sym->name;
      used.insert(name);
      auto ins = size.insert({name, u->shape[k]});
      if (!ins.second && ins.first->second != u->shape[k])
        throw Error("render_c: the symbol " + name + " names dimensions of sizes " + std::to_string(ins.first->second) + " and " +
                    std::to_string(u->shape[k]));
      if (u->sym[k].sym->bound > 0) bound[name] = u->sym[k].sym->bound;
      if (u->op == Op::Var) fed.insert(name);
    }
  }
  // A symbol that no input names has no size at run time: a dynamic program cannot be written, and the graph is rendered with integer
  // loops (the fallback below).
  if (dyn_requested_)
    for (const std::string& name : used)
      if (!fed.count(name)) throw Fallback{};
  // A polynomial dimension must be the size the graph gives it, at the sizes of its symbols (the representative sizes of the inputs).
  if (dyn_requested_)
    for (const UOp* u : order_)
      for (size_t k = 0; k < u->sym.size(); k++) {
        if (u->sym[k].kind != SymDim::Poly) continue;
        const std::optional<int64_t> v = u->sym[k].poly.evaluate(size);
        if (!v || *v != u->shape[k])
          throw Error("render_c: dimension " + std::to_string(k) + " of a " + std::string(name(u->op)) + " " + to_string(u->shape) + " is " +
                      u->sym[k].poly.str() + ", which is " + (v ? std::to_string(*v) : std::string("not known")) + " at the symbols' sizes, not " +
                      std::to_string(u->shape[k]));
      }
  // The dynamic form: the loops are written in the symbols' run-time sizes (if there are symbols at all).
  dyn_ = dyn_requested_ && !size.empty();
  prog_.dynamic = dyn_;
  if (dyn_) {
    // The smallest size of each symbol: a literal cut of a symbolic dimension reads up to its end, so the symbol is at least that.
    std::map<std::string, int64_t> minimum;
    for (const UOp* u : order_) {
      if (u->op != Op::Shrink) continue;
      const size_t r = u->shape.size();
      for (size_t k = 0; k < r; k++) {
        if (u->src[0]->sym[k].kind != SymDim::Sym || u->sym[k].kind != SymDim::Int) continue;
        int64_t& m = minimum[u->src[0]->sym[k].sym->name];
        m = std::max(m, u->arg[r + k]);
      }
    }
    for (const auto& kv : size) {
      sym_index_[kv.first] = static_cast<int>(prog_.symbols.size());
      auto b = bound.find(kv.first), m = minimum.find(kv.first);
      prog_.symbols.push_back(CProgram::Symbol{kv.first, kv.second, b == bound.end() ? 0 : b->second, m == minimum.end() ? 1 : m->second});
    }
    for (const auto& kv : vars) {
      CInput& in = inputs_[static_cast<size_t>(in_index_.at(kv.first))];
      in.syms = bare_symbols(kv.second);
      in.dims = dims_exprs(kv.second);
    }
    prog_.checks = run_checks(order_, bound);
  }
  // what is stored in a buffer
  for (const UOp* u : order_) {
    if (u->op == Op::Const || u->op == Op::Var) {
      if (is_root.count(u)) real_.insert(u);  // an output that is a leaf is copied into its output buffer
      continue;
    }
    if (is_root.count(u) || is_reduce(u->op) || (uses_[u] > 1 && !cheap(u))) real_.insert(u);
  }
  // buffers: outputs first (a repeated root is a copy of its first occurrence), then temporaries
  std::unordered_map<const UOp*, int> out_slot;
  std::vector<std::pair<const UOp*, int>> dup;  // (root, output index) that copy another output
  for (size_t k = 0; k < roots.size(); k++) {
    prog_.outputs.push_back(COutput{roots[k]->dtype, roots[k]->shape, dyn_ ? bare_symbols(roots[k]) : std::vector<std::string>{},
                                    dyn_ ? dims_exprs(roots[k]) : std::vector<Poly>{}});
    if (!out_slot.count(roots[k])) out_slot[roots[k]] = static_cast<int>(k);
    else dup.push_back({roots[k], static_cast<int>(k)});
  }
  // every intermediate is named by its index here; where it lives is decided after the kernels, when they are all known
  std::vector<const UOp*> temps;
  for (const UOp* u : order_) {
    if (!real_.count(u)) continue;
    auto os = out_slot.find(u);
    if (os != out_slot.end()) {
      buf_[u] = "o" + std::to_string(os->second);
    } else {
      buf_[u] = "tmp" + std::to_string(temps.size());
      temps.push_back(u);
    }
  }
  prog_.temporaries = static_cast<int>(temps.size());
  // kernels in order; a leaf output is a copy
  for (const UOp* u : order_) {
    if (!real_.count(u)) continue;
    if (u->op == Op::Const || u->op == Op::Var) {
      // elem_op of a leaf is the leaf itself
    }
    kernel(u, buf_.at(u), "");
  }
  for (const auto& d : dup) {  // an output given twice
    const std::string from = buf_.at(d.first), to = "o" + std::to_string(d.second);
    body_ << (hex_ ? "  __builtin_memcpy(" : "  memcpy(") << to << ", " << from << ", sizeof(" << ctype(d.first->dtype) << ") * " << numel_expr(dims(d.first)) << ");\n";
  }
  // Placement. An intermediate is planned when its largest size is known. It is live from the kernel that writes it to the
  // last kernel that loads it, and the planner gives it a slot in one arena so that live-at-the-same-time intermediates do not
  // overlap. The others keep a malloc of their own, as before.
  std::vector<int64_t> slot(temps.size(), 0);  // bytes reserved in the arena (rounded up to kAlign), for the planned ones
  std::vector<bool> planned(temps.size(), false);
  std::vector<ArenaTensor> tensors;
  for (size_t t = 0; t < temps.size(); t++) {
    const UOp* u = temps[t];
    int64_t bytes = numel(u->shape) * dtype_bytes(u->dtype);   // a Hexagon program has the integer loops of the graph
    if (!hex_ && !max_bytes(u, bound, !dyn_, &bytes)) {
      prog_.unplanned++;
      continue;
    }
    const int start = def_.at(u);
    auto lr = last_read_.find(u);
    ArenaTensor at;
    at.name = planner_name(t);
    at.size = (bytes + kAlign - 1) / kAlign * kAlign;
    at.start = start;
    at.end = lr == last_read_.end() ? start : std::max(start, lr->second);
    slot[t] = at.size;
    planned[t] = true;
    tensors.push_back(at);
    prog_.naive_bytes += at.size;
  }
  const ArenaPlan plan = plan_arena(tensors, kAlign);
  prog_.arena_bytes = plan.arena_bytes;
  // The check that makes a bound safe: each planned intermediate must fit the slot its bound gave it.
  for (size_t t = 0; t < temps.size(); t++) {
    if (!planned[t]) continue;
    const int64_t need = numel(temps[t]->shape) * dtype_bytes(temps[t]->dtype);
    if (need > slot[t]) {
      throw Error("render_c: an intermediate of " + to_string(temps[t]->shape) + " needs " + std::to_string(need) + " bytes, its arena slot has " +
                  std::to_string(slot[t]) + " (a symbol bound is below its size, or a symbolic size was inferred wrongly)");
    }
  }
  // The declarations: one arena (if any), the mallocs of the unplanned intermediates, then the typed pointers into the arena.
  std::ostringstream decl, release;
  if (hex_ && prog_.unplanned > 0) throw Error("render_hexagon: an intermediate has no static size");
  if (hex_ && prog_.arena_bytes > 0) {
    decl << "  uint8_t* arena = nfc_arena;\n";
  } else if (prog_.arena_bytes > 0) {
    decl << "  uint8_t* arena = (uint8_t*)malloc(" << prog_.arena_bytes << ");\n  if (!arena) rc = 1;\n";
    release << "  free(arena);\n";
  }
  for (size_t t = 0; t < temps.size(); t++) {
    if (planned[t]) continue;
    const UOp* u = temps[t];
    decl << "  " << ctype(u->dtype) << "* tmp" << t << " = (" << ctype(u->dtype) << "*)malloc(sizeof(" << ctype(u->dtype) << ") * "
         << numel_expr(dims(u)) << "); if (!tmp" << t << ") rc = 1;\n";
    release << "  free(tmp" << t << ");\n";
  }
  decl << "  if (rc) goto done;\n";
  for (size_t t = 0; t < temps.size(); t++) {
    if (!planned[t]) continue;
    const UOp* u = temps[t];
    decl << "  " << ctype(u->dtype) << "* tmp" << t << " = (" << ctype(u->dtype) << "*)(arena + " << plan.offsets.at(planner_name(t)) << ");\n";
  }
  std::ostringstream src;
  if (profile_) src << "#define _POSIX_C_SOURCE 200809L\n";   // clock_gettime under -std=c99
  if (hex_) {
    src << "/* generated by nfcuop (render_hexagon): " << prog_.kernels << " loop nest(s), " << prog_.vector_kernels << " in HVX vectors, "
        << temps.size() << " intermediate buffer(s) (" << prog_.arena_bytes << " static arena byte(s)) */\n"
        << "#include <stdint.h>\n"
        << "#define NAN __builtin_nan(\"\")\n#define INFINITY __builtin_inf()\n"
        << "#if defined(__hexagon__)\n"
        << "double __hexagon_sqrt(double);   /* build/hexagon/rt.s (compiler-rt) */\n"
        << "#define nfc_sqrt __hexagon_sqrt\n"
        << "#else\n#define nfc_sqrt __builtin_sqrt\n#endif\n"
        // One HVX vector: 32 lanes of int32 (GCC vector extensions, so the program also builds for the host). Unsigned lanes make
        // + - * wrap; a comparison gives -1 or 0 per lane.
        << "typedef int32_t nfc_vi32 __attribute__((vector_size(128)));\n"
        << "typedef uint32_t nfc_vu32 __attribute__((vector_size(128)));\n"
        << "static inline nfc_vi32 nfc_vld(const int32_t* p) { nfc_vi32 v; __builtin_memcpy(&v, p, sizeof v); return v; }\n"
        << "static inline void nfc_vst(int32_t* p, nfc_vi32 v) { __builtin_memcpy(p, &v, sizeof v); }\n"
        << "static inline nfc_vi32 nfc_vsplat(int32_t x) { nfc_vi32 v = {0}; return v + x; }\n"
        << "static inline nfc_vi32 nfc_vadd(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a + (nfc_vu32)b); }\n"
        << "static inline nfc_vi32 nfc_vsub(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a - (nfc_vu32)b); }\n"
        << "static inline nfc_vi32 nfc_vmul(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)((nfc_vu32)a * (nfc_vu32)b); }\n"
        << "static inline nfc_vi32 nfc_vneg(nfc_vi32 a) { return (nfc_vi32)(-(nfc_vu32)a); }\n"
        << "static inline nfc_vi32 nfc_vsel(nfc_vi32 m, nfc_vi32 a, nfc_vi32 b) { return (a & m) | (b & ~m); }\n"
        << "static inline nfc_vi32 nfc_vlt(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a < b); }\n"
        << "static inline nfc_vi32 nfc_vne(nfc_vi32 a, nfc_vi32 b) { return (nfc_vi32)(a != b); }\n"
        << "#if defined(__HVX__) && __HVX_LENGTH__ == 128\n"
        << "static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return __builtin_HEXAGON_V6_vmaxw_128B(a, b); }\n"
        << "#else\n"
        << "static inline nfc_vi32 nfc_vmax(nfc_vi32 a, nfc_vi32 b) { return nfc_vsel(nfc_vlt(b, a), a, b); }\n"
        << "#endif\n";
    if (prog_.arena_bytes > 0) src << "static uint8_t nfc_arena[" << prog_.arena_bytes << "] __attribute__((aligned(128)));\n";
    src << "\n";
  } else {
  src << "/* generated by nfcuop (render_c): " << prog_.kernels << " loop nest(s), " << temps.size() << " intermediate buffer(s) ("
      << prog_.arena_bytes << " arena byte(s), " << prog_.unplanned << " malloc'd) */\n"
      << "#include <stdint.h>\n#include <stdlib.h>\n#include <string.h>\n#include <math.h>\n\n";
  }
  src
      << "static inline int32_t nfc_max_i32(int32_t a, int32_t b) { return a > b ? a : b; }\n"
      << "static inline int64_t nfc_max_i64(int64_t a, int64_t b) { return a > b ? a : b; }\n"
      << "static inline float nfc_max_f32(float a, float b) { return a != a ? b : b != b ? a : a > b ? a : b; }\n"
      << "static inline double nfc_max_f64(double a, double b) { return a != a ? b : b != b ? a : a > b ? a : b; }\n"
      << "static inline uint8_t nfc_max_u8(uint8_t a, uint8_t b) { return a > b ? a : b; }\n"
      << "static inline int32_t nfc_idiv_i32(int32_t a, int32_t b) { return b == 0 ? 0 : b == -1 ? (int32_t)((uint32_t)0 - (uint32_t)a) : a / b; }\n"
      << "static inline int64_t nfc_idiv_i64(int64_t a, int64_t b) { return b == 0 ? 0 : b == -1 ? (int64_t)((uint64_t)0 - (uint64_t)a) : a / b; }\n"
      << "static inline int32_t nfc_shl_i32(int32_t a, int32_t c) { return (c < 0 || c >= 32) ? 0 : (int32_t)((uint32_t)a << c); }\n"
      << "static inline int32_t nfc_shr_i32(int32_t a, int32_t c) { return (c < 0 || c >= 32) ? (a < 0 ? -1 : 0) : (a < 0 ? ~(~a >> c) : a >> c); }\n"
      << "static inline int64_t nfc_shl_i64(int64_t a, int64_t c) { return (c < 0 || c >= 64) ? 0 : (int64_t)((uint64_t)a << c); }\n"
      << "static inline int64_t nfc_shr_i64(int64_t a, int64_t c) { return (c < 0 || c >= 64) ? (a < 0 ? -1 : 0) : (a < 0 ? ~(~a >> c) : a >> c); }\n"
      << "static inline int32_t nfc_mod_i32(int32_t a, int32_t b) { return (b == 0 || b == -1) ? 0 : a % b; }\n"
      << "static inline int64_t nfc_mod_i64(int64_t a, int64_t b) { return (b == 0 || b == -1) ? 0 : a % b; }\n"
      << "static inline int32_t nfc_wrap32(int64_t v) { return (int32_t)(uint32_t)(uint64_t)v; }\n"
      << "static inline int32_t nfc_f2i32(double v) { if (v != v) return 0; if (v >= 2147483647.0) return INT32_MAX; if (v <= -2147483648.0) return INT32_MIN; return (int32_t)v; }\n"
      << "static inline int64_t nfc_f2i64(double v) { if (v != v) return 0; if (v >= 9223372036854775808.0) return INT64_MAX; if (v <= -9223372036854775808.0) return INT64_MIN; return (int64_t)v; }\n";
  // Int8 (quantized data): its helpers only in programs that have an Int8 node, so the others are unchanged
  if (std::any_of(order_.begin(), order_.end(), [](const UOp* u) { return u->dtype == DType::Int8; })) src
      << "static inline int8_t nfc_max_i8(int8_t a, int8_t b) { return a > b ? a : b; }\n"
      << "static inline int8_t nfc_idiv_i8(int8_t a, int8_t b) { return b == 0 ? 0 : (int8_t)(uint8_t)(uint32_t)(a / b); }\n"
      << "static inline int8_t nfc_mod_i8(int8_t a, int8_t b) { return (b == 0 || b == -1) ? 0 : (int8_t)(a % b); }\n"
      << "static inline int8_t nfc_shl_i8(int8_t a, int8_t c) { return (c < 0 || c >= 8) ? 0 : (int8_t)(uint8_t)((uint32_t)a << c); }\n"
      << "static inline int8_t nfc_shr_i8(int8_t a, int8_t c) { return (c < 0 || c >= 8) ? (a < 0 ? -1 : 0) : (int8_t)(a >> c); }\n"
      << "static inline int8_t nfc_wrap8(int64_t v) { return (int8_t)(uint8_t)(uint64_t)v; }\n"
      << "static inline int8_t nfc_f2i8(double v) { if (v != v) return 0; if (v >= 127.0) return 127; if (v <= -128.0) return -128; return (int8_t)v; }\n"
      ;
  src << "\n";
  if (profile_) {
    // one start and end per kernel, overwritten by each run; nfcuop_prof_read copies them out for the host
    const int n = std::max(1, prog_.kernels);
    src << "#include <time.h>\n"
        << "static double nfc_now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3; }\n"
        << "static double nfc_prof_b[" << n << "], nfc_prof_e[" << n << "];\n"
        << "int nfcuop_prof_count(void) { return " << prog_.kernels << "; }\n"
        << "void nfcuop_prof_read(double* begin, double* end) { for (int k = 0; k < " << prog_.kernels
        << "; k++) { begin[k] = nfc_prof_b[k]; end[k] = nfc_prof_e[k]; } }\n\n";
  }
  if (dyn_) {
    src << "int nfcuop_run(const void* const* in, void* const* out, const int64_t* sizes) {\n  int rc = 0;\n";
    for (size_t j = 0; j < prog_.symbols.size(); j++)
      src << "  const int64_t nfc_sz" << j << " = sizes[" << j << "];  /* " << prog_.symbols[j].name << " */\n";
  } else {
    src << "int nfcuop_run(const void* const* in, void* const* out) {\n  int rc = 0;\n";
  }
  for (size_t k = 0; k < inputs_.size(); k++)
    src << "  const " << ctype(inputs_[k].dtype) << "* in_" << k << " = (const " << ctype(inputs_[k].dtype) << "*)in[" << k << "];  /* " << inputs_[k].name << " */\n";
  for (size_t k = 0; k < roots.size(); k++) src << "  " << ctype(roots[k]->dtype) << "* o" << k << " = (" << ctype(roots[k]->dtype) << "*)out[" << k << "];\n";
  src << decl.str() << body_.str() << "done:\n" << release.str() << "  return rc;\n}\n";
  prog_.source = src.str();
  prog_.inputs = inputs_;
  if (hex_) prog_.target = "hexagon";
  return prog_;
}

}  // namespace

CProgram render_c(const std::vector<const UOp*>& roots, bool profile) {
  try {
    Renderer r(true, profile);
    return r.run(roots);
  } catch (const Fallback&) {
    // a dimension that the run-time sizes cannot be written in: the integer loops of the graph as built
    Renderer r(false, profile);
    return r.run(roots);
  }
}

CProgram render_hexagon(const std::vector<const UOp*>& roots) {
  Renderer r(false, false, true);
  return r.run(roots);
}

void CModule::kernel_times(std::vector<double>& begin, std::vector<double>& end) const {
  if (!prof_read_) throw Error("CModule: the program was not rendered with profile");
  const int n = prof_count_();
  begin.assign(static_cast<size_t>(n), 0.0);
  end.assign(static_cast<size_t>(n), 0.0);
  prof_read_(begin.data(), end.data());
}

// ---- compiling and running ----

namespace {

std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

std::shared_ptr<CModule> CModule::compile(const CProgram& p, const std::string& cc_in) {
  std::string cc = cc_in;
  if (cc.empty()) {
    const char* env = std::getenv("NFCUOP_CC");
    cc = env && *env ? env : "cc";
  }
  const char* tmpdir = std::getenv("TMPDIR");
  std::string tmpl = std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/nfcuop-XXXXXX";
  std::vector<char> dir(tmpl.begin(), tmpl.end());
  dir.push_back(0);
  if (!mkdtemp(dir.data())) throw Error("CModule: cannot create a temporary directory");
  const std::string d = dir.data(), c = d + "/prog.c", so = d + "/prog.so", log = d + "/log.txt";
  { std::ofstream f(c); f << p.source; }
  const bool plain = cc.find("nfcxx") != std::string::npos;  // the nfcxx driver takes -shared and -o; the gcc/clang flags are for cc
  std::string cmd = cc + (plain ? " -shared" : " -O2 -shared -fPIC -ffp-contract=off -fwrapv") + " -o " + so + " " + c + (plain ? "" : " -lm") + " > " + log + " 2>&1";
  int rc = std::system(cmd.c_str());
  std::string output = read_file(log);
  auto cleanup = [&] { unlink(c.c_str()); unlink(so.c_str()); unlink(log.c_str()); rmdir(d.c_str()); };
  if (rc != 0) {
    cleanup();
    throw Error("CModule: compiling the generated C failed (" + cc + "):\n" + output);
  }
  void* h = dlopen(so.c_str(), RTLD_NOW | RTLD_LOCAL);
  std::string err = h ? "" : dlerror();
  cleanup();
  if (!h) throw Error("CModule: dlopen failed: " + err);
  std::shared_ptr<CModule> m(new CModule());
  if (p.dynamic) {
    m->dyn_fn_ = reinterpret_cast<int (*)(const void* const*, void* const*, const int64_t*)>(dlsym(h, "nfcuop_run"));
    if (!m->dyn_fn_) { dlclose(h); throw Error("CModule: nfcuop_run not found"); }
  } else {
    m->fn_ = reinterpret_cast<int (*)(const void* const*, void* const*)>(dlsym(h, "nfcuop_run"));
    if (!m->fn_) { dlclose(h); throw Error("CModule: nfcuop_run not found"); }
    m->prof_count_ = reinterpret_cast<int (*)()>(dlsym(h, "nfcuop_prof_count"));
    m->prof_read_ = reinterpret_cast<void (*)(double*, double*)>(dlsym(h, "nfcuop_prof_read"));
  }
  m->prog_ = p;
  m->handle_ = h;
  return m;
}

CModule::~CModule() {
  if (handle_) dlclose(handle_);
}

namespace {

// raw storage of an Array in the C types
std::vector<unsigned char> to_raw(const Array& a) {
  size_t sz = static_cast<size_t>(dtype_bytes(a.dtype));
  std::vector<unsigned char> raw(sz * a.data.size() + 8);  // never empty
  for (size_t k = 0; k < a.data.size(); k++) {
    const Scalar& s = a.data[k];
    unsigned char* p = raw.data() + k * sz;
    switch (a.dtype) {
      case DType::Bool: *p = s.i ? 1 : 0; break;
      case DType::Int32: { int32_t v = static_cast<int32_t>(s.i); std::memcpy(p, &v, 4); break; }
      case DType::Int64: { int64_t v = s.i; std::memcpy(p, &v, 8); break; }
      case DType::Int8: { int8_t v = static_cast<int8_t>(s.i); std::memcpy(p, &v, 1); break; }
      case DType::Float32: { float v = static_cast<float>(s.f); std::memcpy(p, &v, 4); break; }
      case DType::Float64: { double v = s.f; std::memcpy(p, &v, 8); break; }
    }
  }
  return raw;
}

Array from_raw(DType d, const Shape& shape, const unsigned char* raw) {
  Array a;
  a.dtype = d;
  a.shape = shape;
  size_t sz = static_cast<size_t>(dtype_bytes(d));
  for (int64_t k = 0; k < numel(shape); k++) {
    const unsigned char* p = raw + static_cast<size_t>(k) * sz;
    switch (d) {
      case DType::Bool: a.data.push_back(Scalar::from_int(d, *p != 0)); break;
      case DType::Int32: { int32_t v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int64: { int64_t v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Int8: { int8_t v; std::memcpy(&v, p, 1); a.data.push_back(Scalar::from_int(d, v)); break; }
      case DType::Float32: { float v; std::memcpy(&v, p, 4); a.data.push_back(Scalar::from_double(d, v)); break; }
      case DType::Float64: { double v; std::memcpy(&v, p, 8); a.data.push_back(Scalar::from_double(d, v)); break; }
    }
  }
  return a;
}

}  // namespace

// "N=2, M=5": the sizes a run was given, for the messages of the run-time conditions.
static std::string sizes_text(const std::map<std::string, int64_t>& value) {
  std::string out;
  for (const auto& kv : value) out += (out.empty() ? "" : ", ") + kv.first + "=" + std::to_string(kv.second);
  return out.empty() ? std::string("no symbols") : out;
}

std::vector<Array> CModule::run(const std::map<std::string, Array>& feeds) const {
  // the run-time size of each symbol, from the feeds (dynamic programs)
  std::map<std::string, int64_t> value;
  std::vector<std::vector<unsigned char>> in_raw, out_raw;
  std::vector<const void*> in_ptr;
  for (const CInput& in : prog_.inputs) {
    auto it = feeds.find(in.name);
    if (it == feeds.end()) throw Error("CModule: no value for input " + in.name);
    const Array& a = it->second;
    if (a.dtype != in.dtype)
      throw Error("CModule: input " + in.name + " is " + name(in.dtype) + to_string(in.shape) + ", given " + name(a.dtype) + to_string(a.shape));
    if (!prog_.dynamic) {
      if (a.shape != in.shape)
        throw Error("CModule: input " + in.name + " is " + name(in.dtype) + to_string(in.shape) + ", given " + name(a.dtype) + to_string(a.shape));
    } else {
      if (a.shape.size() != in.shape.size())
        throw Error("CModule: input " + in.name + " has rank " + std::to_string(in.shape.size()) + ", given " + std::to_string(a.shape.size()));
      for (size_t k = 0; k < in.shape.size(); k++) {
        const std::optional<std::string> name = in.dims[k].single_symbol();
        if (!name) {   // an integer, checked here; a polynomial is checked once the sizes are known
          if (!in.dims[k].is_symbolic() && a.shape[k] != in.shape[k])
            throw Error("CModule: input " + in.name + " has size " + std::to_string(in.shape[k]) + " in dimension " + std::to_string(k) + ", given " +
                        std::to_string(a.shape[k]));
          continue;
        }
        if (a.shape[k] < 1) throw Error("CModule: input " + in.name + " has size " + std::to_string(a.shape[k]) + " in dimension " + std::to_string(k));
        auto ins = value.insert({*name, a.shape[k]});
        if (!ins.second && ins.first->second != a.shape[k])
          throw Error("CModule: the symbol " + *name + " is " + std::to_string(ins.first->second) + " and " + std::to_string(a.shape[k]) + " in the feeds");
      }
    }
    in_raw.push_back(to_raw(a));
    in_ptr.push_back(in_raw.back().data());
  }
  std::vector<int64_t> sizes;
  for (const CProgram::Symbol& s : prog_.symbols) {
    const int64_t v = value.at(s.name);
    if (s.bound != 0 && v > s.bound)
      throw Error("CModule: the symbol " + s.name + " is " + std::to_string(v) + ", above its bound " + std::to_string(s.bound));
    if (v < s.minimum)
      throw Error("CModule: the symbol " + s.name + " is " + std::to_string(v) + ", below " + std::to_string(s.minimum) +
                  ", the size a cut of it needs");
    sizes.push_back(v);
  }
  // the conditions of the graph's polynomial dimensions and cuts, at these sizes
  for (const CProgram::Check& c : prog_.checks) {
    const std::optional<int64_t> v = c.value.evaluate(value);
    if (!v) throw Error("CModule: cannot evaluate the run-time condition (" + c.what + ") at " + sizes_text(value));
    if (*v < 0) throw Error("CModule: " + c.what + " fails at " + sizes_text(value));
  }
  // a polynomial input dimension is the size its feed has
  if (prog_.dynamic)
    for (const CInput& in : prog_.inputs) {
      const Array& a = feeds.at(in.name);
      for (size_t k = 0; k < in.shape.size(); k++) {
        if (in.dims[k].single_symbol() || !in.dims[k].is_symbolic()) continue;
        const std::optional<int64_t> v = in.dims[k].evaluate(value);
        if (!v || *v != a.shape[k])
          throw Error("CModule: input " + in.name + " has size " + std::to_string(a.shape[k]) + " in dimension " + std::to_string(k) +
                      ", and its dimension " + in.dims[k].str() + " is " + (v ? std::to_string(*v) : std::string("not known")) + " at " +
                      sizes_text(value));
      }
    }
  std::vector<Shape> out_shape;
  std::vector<void*> out_ptr;
  for (const COutput& o : prog_.outputs) {
    Shape shape = o.shape;
    if (prog_.dynamic)
      for (size_t k = 0; k < shape.size(); k++) {
        const std::optional<int64_t> v = o.dims[k].evaluate(value);
        if (!v) throw Error("CModule: cannot evaluate the shape of an output at " + sizes_text(value));
        shape[k] = *v;
      }
    size_t sz = static_cast<size_t>(dtype_bytes(o.dtype));
    out_raw.emplace_back(sz * static_cast<size_t>(numel(shape)) + 8);
    out_ptr.push_back(out_raw.back().data());
    out_shape.push_back(shape);
  }
  const int rc = prog_.dynamic ? dyn_fn_(in_ptr.data(), out_ptr.data(), sizes.data()) : fn_(in_ptr.data(), out_ptr.data());
  if (rc != 0) throw Error("CModule: the generated code failed to allocate memory");
  std::vector<Array> out;
  for (size_t k = 0; k < prog_.outputs.size(); k++) out.push_back(from_raw(prog_.outputs[k].dtype, out_shape[k], out_raw[k].data()));
  return out;
}

// ---- Hexagon ----

namespace {

std::string shell_quote(const std::string& s) {
  std::string out = "'";
  for (char c : s) out += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return out + "'";
}

std::string env_or(const char* name, const std::string& fallback) {
  const char* v = std::getenv(name);
  return v && *v ? std::string(v) : fallback;
}

int64_t elem_bytes(DType d) { return dtype_bytes(d); }

// The freestanding entry of a Hexagon program (Linux user mode, no libc): the inputs are read from stdin in the order of
// CProgram::inputs, the outputs written to stdout in order, and the exit status is nfcuop_run's (101: stdin ended early,
// 102: stdout failed). memcpy and memset (and __hexagon_memcpy_likely_aligned_min32bytes_mult8bytes) are what clang calls for copies it
// does not inline.
std::string hexagon_harness(const CProgram& p) {
  std::ostringstream h;
  h << "\n/* ---- harness (HexagonModule) ---- */\n"
    << "static long nfc_sys3(long n, long a, long b, long c) {\n"
    << "  register long r6 __asm__(\"r6\") = n;\n  register long r0 __asm__(\"r0\") = a;\n"
    << "  register long r1 __asm__(\"r1\") = b;\n  register long r2 __asm__(\"r2\") = c;\n"
    << "  __asm__ volatile(\"trap0(#0)\" : \"+r\"(r0) : \"r\"(r6), \"r\"(r1), \"r\"(r2) : \"memory\");\n  return r0;\n}\n"
    << "void* memcpy(void* d, const void* s, __SIZE_TYPE__ n) { char* p = d; const char* q = s; while (n--) *p++ = *q++; return d; }\n"
    << "void* memset(void* d, int c, __SIZE_TYPE__ n) { char* p = d; while (n--) *p++ = (char)c; return d; }\n"
    // what clang calls for a large copy between buffers it knows are aligned (compiler-rt's, which rt.s does not have)
    << "void* __hexagon_memcpy_likely_aligned_min32bytes_mult8bytes(void* d, const void* s, unsigned n) { return memcpy(d, s, n); }\n"
    << "static int nfc_io(long sys, int fd, uint8_t* p, long n) {\n"
    << "  while (n > 0) { long r = nfc_sys3(sys, fd, (long)p, n); if (r <= 0) return 1; p += r; n -= r; }\n  return 0;\n}\n";
  for (size_t k = 0; k < p.inputs.size(); k++)
    h << "static uint8_t nfc_in" << k << "[" << numel(p.inputs[k].shape) * elem_bytes(p.inputs[k].dtype) << "] __attribute__((aligned(128)));\n";
  for (size_t k = 0; k < p.outputs.size(); k++)
    h << "static uint8_t nfc_out" << k << "[" << numel(p.outputs[k].shape) * elem_bytes(p.outputs[k].dtype) << "] __attribute__((aligned(128)));\n";
  h << "int main(void) {\n";
  h << "  const void* in[" << std::max<size_t>(1, p.inputs.size()) << "] = {0};\n";
  h << "  void* out[" << std::max<size_t>(1, p.outputs.size()) << "] = {0};\n";
  for (size_t k = 0; k < p.inputs.size(); k++)
    h << "  if (nfc_io(63, 0, nfc_in" << k << ", sizeof nfc_in" << k << ")) return 101;\n  in[" << k << "] = nfc_in" << k << ";\n";
  for (size_t k = 0; k < p.outputs.size(); k++) h << "  out[" << k << "] = nfc_out" << k << ";\n";
  h << "  int rc = nfcuop_run(in, out);\n  if (rc) return rc;\n";
  for (size_t k = 0; k < p.outputs.size(); k++) h << "  if (nfc_io(64, 1, nfc_out" << k << ", sizeof nfc_out" << k << ")) return 102;\n";
  h << "  return 0;\n}\n"
    << "void _start(void) { nfc_sys3(94, main(), 0, 0); for (;;) {} }\n";
  return h.str();
}

}  // namespace

// ---- kernel generators as scripts ----

namespace {

std::string json_string(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
    else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out += b; }
    else out += static_cast<char>(c);
  }
  return out + "\"";
}

std::string json_ints(const Shape& v) {
  std::string out = "[";
  for (size_t k = 0; k < v.size(); k++) out += (k ? ", " : "") + std::to_string(v[k]);
  return out + "]";
}

// a Const's value, exactly: the integer, or the float as %a ("inf", "-inf", "nan")
std::string json_value(const Scalar& s) {
  if (!is_float(s.dtype)) return std::to_string(s.i);
  if (std::isnan(s.f)) return "nan";
  if (std::isinf(s.f)) return s.f < 0 ? "-inf" : "inf";
  char buf[64];
  std::snprintf(buf, sizeof buf, "%a", s.f);
  return buf;
}

}  // namespace

std::string graph_json(const std::vector<const UOp*>& roots) {
  std::vector<const UOp*> order;
  std::unordered_map<const UOp*, size_t> index;
  for (const UOp* r : roots)
    for (const UOp* u : toposort(r))
      if (index.insert({u, order.size()}).second) order.push_back(u);
  std::map<std::string, const UOp*> vars;
  std::ostringstream o;
  o << "{\"version\": 1, \"nodes\": [\n";
  for (size_t k = 0; k < order.size(); k++) {
    const UOp* u = order[k];
    o << "  {\"op\": \"" << name(u->op) << "\", \"dtype\": \"" << name(u->dtype) << "\", \"shape\": " << json_ints(u->shape)
      << ", \"arg\": " << json_ints(u->arg) << ", \"src\": [";
    for (size_t j = 0; j < u->src.size(); j++) o << (j ? ", " : "") << index.at(u->src[j]);
    o << "]";
    if (u->op == Op::Var) {
      o << ", \"name\": " << json_string(u->name);
      auto it = vars.find(u->name);
      if (it != vars.end() && it->second != u) throw Error("graph_json: two variables named " + u->name + " differ in dtype or shape");
      vars[u->name] = u;
    }
    if (u->op == Op::Const) o << ", \"value\": \"" << json_value(u->value) << "\"";
    o << "}" << (k + 1 < order.size() ? "," : "") << "\n";
  }
  o << "], \"roots\": [";
  for (size_t k = 0; k < roots.size(); k++) o << (k ? ", " : "") << index.at(roots[k]);
  o << "], \"inputs\": [";
  size_t k = 0;
  for (const auto& kv : vars) o << (k++ ? ", " : "") << json_string(kv.first);
  o << "]}\n";
  return o.str();
}

CProgram render_script(const std::vector<const UOp*>& roots, const std::string& script, const ScriptOptions& opt) {
  if (roots.empty()) throw Error("render_script: no outputs");
  if (opt.target != "host" && opt.target != "hexagon") throw Error("render_script: unknown target " + opt.target);
  const char* tmpdir = std::getenv("TMPDIR");
  std::string tmpl = std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/nfcuop-gen-XXXXXX";
  std::vector<char> dir(tmpl.begin(), tmpl.end());
  dir.push_back(0);
  if (!mkdtemp(dir.data())) throw Error("render_script: cannot create a temporary directory");
  const std::string d = dir.data(), in = d + "/graph.json", out = d + "/prog.txt", err = d + "/err.txt";
  { std::ofstream f(in); f << graph_json(roots); }
  // the interpreter by the script's extension: .rb ruby ($NFCUOP_RUBY), .py python3 ($NFCUOP_PYTHON), else the script runs itself
  auto ends = [&](const char* ext) { const size_t n = std::strlen(ext); return script.size() > n && script.compare(script.size() - n, n, ext) == 0; };
  const std::string interp = ends(".rb") ? env_or("NFCUOP_RUBY", "ruby") + " " : ends(".py") ? env_or("NFCUOP_PYTHON", "python3") + " " : "";
  std::string cmd = interp + shell_quote(script) + " --target=" + opt.target;
  for (const std::string& a : opt.args) cmd += " " + shell_quote(a);
  cmd += " < " + shell_quote(in) + " > " + shell_quote(out) + " 2> " + shell_quote(err);
  const int st = std::system(cmd.c_str());
  const std::string text = read_file(out), errors = read_file(err);
  for (const char* f : {"graph.json", "prog.txt", "err.txt"}) unlink((d + "/" + f).c_str());
  rmdir(d.c_str());
  if (!(WIFEXITED(st) && WEXITSTATUS(st) == 0)) throw Error("render_script: " + script + " failed:\n" + errors);
  // the header lines, then `source` and the C source
  CProgram p;
  p.target = opt.target;
  size_t pos = 0;
  bool source = false;
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = text.substr(pos, nl - pos);
    pos = nl + 1;
    if (line == "source") { source = true; break; }
    const size_t sp = line.find(' ');
    const std::string key = line.substr(0, sp), val = sp == std::string::npos ? "" : line.substr(sp + 1);
    if (key == "kernels") p.kernels = std::atoi(val.c_str());
    else if (key == "vector_kernels") p.vector_kernels = std::atoi(val.c_str());
    else if (key == "temporaries") p.temporaries = std::atoi(val.c_str());
    else if (key == "arena_bytes") p.arena_bytes = std::atoll(val.c_str());
    else if (key == "kernel") p.kernel_names.push_back(val);
    else if (!key.empty()) throw Error("render_script: " + script + " wrote an unknown header line: " + line);
  }
  if (!source) throw Error("render_script: " + script + " wrote no `source` line");
  p.source = pos < text.size() ? text.substr(pos) : std::string();
  // the ABI is the graph's: the Vars sorted by name, then the roots in order
  std::map<std::string, const UOp*> vars;
  for (const UOp* r : roots) for (const UOp* u : toposort(r)) if (u->op == Op::Var) vars[u->name] = u;
  for (const auto& kv : vars) p.inputs.push_back(CInput{kv.first, kv.second->dtype, kv.second->shape, {}, {}});
  for (const UOp* r : roots) p.outputs.push_back(COutput{r->dtype, r->shape, {}, {}});
  return p;
}

HexagonToolchain HexagonToolchain::from_env() {
  const std::string root = env_or("NFCXX_ROOT", ".");
  HexagonToolchain t;
  t.clang = env_or("NFCUOP_HEXAGON_CC", "clang");
  t.rt = env_or("NFCUOP_HEXAGON_RT", root + "/build/hexagon/rt.s");
  t.flatlink = env_or("NFCUOP_HEXAGON_FLATLINK", root + "/tests/hexagon/flatlink.rb");
  t.ruby = env_or("NFCUOP_RUBY", "ruby");
  t.qemu = env_or("NFCUOP_HEXAGON_QEMU", "");
  return t;
}

std::shared_ptr<HexagonModule> HexagonModule::build(const CProgram& p, const HexagonToolchain& tc) {
  if (p.target != "hexagon") throw Error("HexagonModule: the program was not rendered by render_hexagon");
  if (p.dynamic) throw Error("HexagonModule: a dynamic program");
  { std::ifstream rt(tc.rt); if (!rt) throw Error("HexagonModule: no " + tc.rt + " (scripts/setup-hexagon-rt.sh builds it)"); }
  const char* tmpdir = std::getenv("TMPDIR");
  std::string tmpl = std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/nfcuop-hex-XXXXXX";
  std::vector<char> dir(tmpl.begin(), tmpl.end());
  dir.push_back(0);
  if (!mkdtemp(dir.data())) throw Error("HexagonModule: cannot create a temporary directory");
  if (!env_or("NFCUOP_HEXAGON_KEEP", "").empty()) std::fprintf(stderr, "HexagonModule: building in %s\n", dir.data());
  std::shared_ptr<HexagonModule> m(new HexagonModule());
  m->prog_ = p;
  m->tc_ = tc;
  m->dir_ = dir.data();
  const std::string d = m->dir_, c = d + "/prog.c", s = d + "/prog.s", all = d + "/all.s", o = d + "/prog.o", log = d + "/log.txt";
  m->elf_ = d + "/prog.elf";
  { std::ofstream f(c); f << p.source << hexagon_harness(p); }
  const std::string cc = tc.clang + " --target=hexagon-unknown-linux-musl -m" + tc.cpu + " -mhvx -mhvx-length=128b -ffreestanding -fno-pic -G0";
  auto step = [&](const std::string& what, const std::string& cmd) {
    if (std::system((cmd + " > " + shell_quote(log) + " 2>&1").c_str()) != 0)
      throw Error("HexagonModule: " + what + " failed:\n" + cmd + "\n" + read_file(log));
  };
  step("compiling the generated C", cc + " -O2 -fwrapv -ffp-contract=off -S " + shell_quote(c) + " -o " + shell_quote(s));
  m->asm_ = read_file(s);
  { std::ofstream f(all); f << m->asm_ << "\n" << read_file(tc.rt); }
  step("assembling", cc + " -c " + shell_quote(all) + " -o " + shell_quote(o));
  step("linking (flatlink.rb)", tc.ruby + " " + shell_quote(tc.flatlink) + " " + shell_quote(o) + " " + shell_quote(m->elf_) + " _start");
  step("chmod", "chmod +x " + shell_quote(m->elf_));
  return m;
}

HexagonModule::~HexagonModule() {
  if (dir_.empty() || !env_or("NFCUOP_HEXAGON_KEEP", "").empty()) return;   // NFCUOP_HEXAGON_KEEP=1: keep the files, for debugging
  for (const char* f : {"prog.c", "prog.s", "all.s", "prog.o", "prog.elf", "log.txt", "in.bin", "out.bin", "err.txt"}) unlink((dir_ + "/" + f).c_str());
  rmdir(dir_.c_str());
}

std::vector<Array> HexagonModule::run(const std::map<std::string, Array>& feeds) const {
  if (tc_.qemu.empty()) throw Error("HexagonModule: no qemu-hexagon to run the program ($NFCUOP_HEXAGON_QEMU)");
  const std::string in = dir_ + "/in.bin", out = dir_ + "/out.bin", err = dir_ + "/err.txt";
  {
    std::ofstream f(in, std::ios::binary);
    for (const CInput& ci : prog_.inputs) {
      auto it = feeds.find(ci.name);
      if (it == feeds.end()) throw Error("HexagonModule: no value for input " + ci.name);
      if (it->second.dtype != ci.dtype || it->second.shape != ci.shape)
        throw Error("HexagonModule: input " + ci.name + " is " + name(ci.dtype) + to_string(ci.shape) + ", given " + name(it->second.dtype) +
                    to_string(it->second.shape));
      const std::vector<unsigned char> raw = to_raw(it->second);
      f.write(reinterpret_cast<const char*>(raw.data()), static_cast<std::streamsize>(numel(ci.shape) * elem_bytes(ci.dtype)));
    }
  }
  const std::string cmd = tc_.qemu + " " + shell_quote(elf_) + " < " + shell_quote(in) + " > " + shell_quote(out) + " 2> " + shell_quote(err);
  const int st = std::system(cmd.c_str());
  const int rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  if (rc != 0) throw Error("HexagonModule: the program exited with " + std::to_string(rc) + ":\n" + read_file(err));
  const std::string bytes = read_file(out);
  std::vector<Array> res;
  size_t off = 0;
  for (const COutput& co : prog_.outputs) {
    const size_t n = static_cast<size_t>(numel(co.shape) * elem_bytes(co.dtype));
    if (off + n > bytes.size()) throw Error("HexagonModule: the program wrote " + std::to_string(bytes.size()) + " bytes, fewer than its outputs");
    res.push_back(from_raw(co.dtype, co.shape, reinterpret_cast<const unsigned char*>(bytes.data()) + off));
    off += n;
  }
  return res;
}

}  // namespace nfcuop
