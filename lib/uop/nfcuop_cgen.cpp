// nfcuop C rendering. See nfcuop_cgen.hpp.
#include "nfcuop_cgen.hpp"

#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "nfcuop_arena.hpp"
#include "nfcuop_cuda.hpp"
#include "nfcuop_opencl.hpp"
#include "nfcuop_metal.hpp"

namespace nfcuop {

namespace {

// Every intermediate starts at a multiple of this many bytes in the arena (the widest scalar is 8 bytes).
const int64_t kAlign = 16;
// OpenCL intermediates start at multiples of 64 bytes: the base address a 2D block read needs.
const int64_t kAlignOpenCL = 64;
// The SIMD-group width of Apple GPUs, which the Metal kernels are written for (MetalModule checks it).
const int kMetalLanes = 32;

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

// Set while an OpenCL program is rendered: OpenCL C's 64-bit integer literals take an L suffix (long), not LL.
bool g_opencl_literals = false;

std::string lit(const Scalar& s) {
  char buf[96];
  const char* ll = g_opencl_literals ? "L" : "LL";
  switch (s.dtype) {
    case DType::Bool: return s.i ? "((uint8_t)1)" : "((uint8_t)0)";
    case DType::Int32:
      if (s.i == INT32_MIN) return "(-2147483647 - 1)";
      return "((int32_t)" + std::to_string(s.i) + ")";
    case DType::Int8: return "((int8_t)" + std::to_string(s.i) + ")";
    case DType::Int64:
      if (s.i == INT64_MIN) return std::string("(-9223372036854775807") + ll + " - 1)";
      return "((int64_t)" + std::to_string(s.i) + ll + ")";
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
  std::string bind(const std::string& e) { return bind(type, e); }
  // CUDA programs (share): equal expressions share a temporary, and every load is one, guarded by the conditions of the Pads
  // around it. The taps of a stencil, and the elements a thread computes, then load each element once, and no arithmetic sits
  // in a branch. For equal indices to be equal text, an index is a base plus a constant (affine), and a base may be known to be
  // a multiple of something (multiple), which makes / and % of it constants.
  bool share = false;
  int loads = 0;
  std::unordered_map<std::string, std::string> seen;
  std::unordered_map<std::string, std::pair<std::string, int64_t>> affine;
  std::unordered_map<std::string, int64_t> multiple;
  std::vector<std::pair<std::string, std::string>> conds;    // (condition, base of the index it checks): the Pads around the node
  std::vector<std::pair<std::string, std::string>> inside;   // the same for the element being computed, when it may lie outside
  std::string bind(const std::string& t, const std::string& e) {
    if (atomic(e)) return e;
    if (share) {
      auto it = seen.find(t + " " + e);
      if (it != seen.end()) return it->second;
    }
    std::string n = "t" + std::to_string(tmp++);
    stmts.push_back("const " + t + " " + n + " = " + e + ";");
    if (share) seen[t + " " + e] = n;
    return n;
  }
  std::pair<std::string, int64_t> split(const std::string& e) const {
    auto it = affine.find(e);
    return it == affine.end() ? std::make_pair(e, int64_t{0}) : it->second;
  }
  std::string add(const std::string& e, int64_t c) {
    const auto [base, k0] = split(e);
    const int64_t k = k0 + c;
    if (k == 0) return base;
    if (base == "0") return std::to_string(k);
    const std::string n = bind("(" + base + (k < 0 ? " - " : " + ") + std::to_string(k < 0 ? -k : k) + ")");
    affine[n] = {base, k};
    return n;
  }
  std::string div(const std::string& e, int64_t d) {
    if (d == 1) return e;
    const auto [base, k] = split(e);
    auto m = multiple.find(base);
    if (m == multiple.end() || m->second % d) return bind("(" + e + " / " + std::to_string(d) + ")");
    const std::string q = bind("(" + base + " / " + std::to_string(d) + ")");
    multiple[q] = m->second / d;
    return add(q, k >= 0 ? k / d : -((-k + d - 1) / d));   // floor: an index below 0 is guarded
  }
  std::string mod(const std::string& e, int64_t d) {
    const auto [base, k] = split(e);
    auto m = multiple.find(base);
    if (m == multiple.end() || m->second % d) return bind("(" + e + " % " + std::to_string(d) + ")");
    return std::to_string((k % d + d) % d);
  }
  // the condition that index e lies in [0, n)
  std::string within(const std::string& e, int64_t n) {
    const std::string u = std::string(type) == "int32_t" ? "uint32_t" : "uint64_t";
    return bind("bool", "(" + u + ")" + e + " < " + std::to_string(n) + "u");
  }
  std::string load(DType dt, const std::string& e) {
    if (!share) return e;
    std::vector<std::string> all;
    for (const auto& c : conds) if (std::find(all.begin(), all.end(), c.first) == all.end()) all.push_back(c.first);
    for (const auto& c : inside)   // a Pad's condition on the same base keeps the address inside the buffer already
      if (std::none_of(conds.begin(), conds.end(), [&](const auto& p) { return p.second == c.second; })) all.push_back(c.first);
    std::sort(all.begin(), all.end());
    std::string cond;
    for (const std::string& c : all) cond += (cond.empty() ? "" : " && ") + c;
    const std::string T = ctype(dt);
    const size_t before = stmts.size();
    const std::string v = bind(T, cond.empty() ? e : "(" + cond + ") ? " + e + " : (" + T + ")0");
    loads += stmts.size() > before;
    return v;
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

// ---- strided views and matmuls (render_opencl) ----
//
// A strided view: element i of a node (a chain of movement ops over `base`) is base[off + sum_k i_k * st[k]], in elements of the
// base's row-major storage. A dimension of size 1 has stride 0.
struct View {
  std::vector<int64_t> st;
  int64_t off = 0;
  const UOp* base = nullptr;
};

// The strides of `ns` for a reshape of a view with sizes `os` and strides `ost`; false when the reshape splits or merges
// dimensions that are not contiguous in the view (no strided form).
bool reshape_strides(const Shape& os, const std::vector<int64_t>& ost, const Shape& ns, std::vector<int64_t>* nst) {
  std::vector<std::pair<int64_t, int64_t>> o;   // the source dimensions above 1: (size, stride)
  for (size_t k = 0; k < os.size(); k++) if (os[k] != 1) o.push_back({os[k], ost[k]});
  nst->assign(ns.size(), 0);
  size_t i = 0, j = 0;
  while (j < ns.size()) {
    if (ns[j] == 1) { j++; continue; }
    if (i >= o.size()) return false;
    const size_t i0 = i;
    int64_t po = o[i].first, pn = ns[j];
    std::vector<size_t> js{j++};
    while (po != pn) {
      if (po < pn) {
        if (++i >= o.size()) return false;
        po *= o[i].first;
      } else {
        while (j < ns.size() && ns[j] == 1) j++;
        if (j >= ns.size()) return false;
        pn *= ns[j];
        js.push_back(j++);
      }
    }
    for (size_t q = i0; q < i; q++)
      if (o[q].second != o[q + 1].second * o[q + 1].first) return false;   // the merged source dimensions are not contiguous
    int64_t st = o[i].second;
    for (auto it = js.rbegin(); it != js.rend(); ++it) {
      (*nst)[*it] = st;
      st *= ns[*it];
    }
    i++;
  }
  return i == o.size();
}

// The view of x over the node under its movement ops, or over the first node of `stop` (stored nodes) on the way; false for a
// Const base, or for a Pad, a Flip or a reshape with no strided form on the way, which is then *cut (the node to store so
// that the rest of the chain is a view of it).
bool view_of(const UOp* x, View* v, const std::unordered_set<const UOp*>* stop = nullptr, const UOp** cut = nullptr) {
  if (!is_movement(x->op) || (stop && stop->count(x))) {
    if (x->op == Op::Const) return false;
    v->base = x;
    v->off = 0;
    v->st.assign(x->shape.size(), 0);
    int64_t st = 1;
    for (size_t k = x->shape.size(); k-- > 0;) {
      v->st[k] = x->shape[k] == 1 ? 0 : st;
      st *= x->shape[k];
    }
    return true;
  }
  View s;
  if (!view_of(x->src[0], &s, stop, cut)) return false;
  const UOp* src = x->src[0];
  const size_t r = src->shape.size();
  v->base = s.base;
  v->off = s.off;
  v->st.assign(x->shape.size(), 0);
  switch (x->op) {
    case Op::Permute:
      for (size_t k = 0; k < x->shape.size(); k++) v->st[k] = s.st[static_cast<size_t>(x->arg[k])];
      break;
    case Op::Expand:
      for (size_t k = 0; k < r; k++) v->st[k] = src->shape[k] == 1 ? 0 : s.st[k];
      break;
    case Op::Shrink:
      for (size_t k = 0; k < r; k++) {
        v->off += x->arg[k] * s.st[k];
        v->st[k] = x->shape[k] == 1 ? 0 : s.st[k];
      }
      break;
    case Op::Reshape:
      if (!reshape_strides(src->shape, s.st, x->shape, &v->st)) {
        if (cut) *cut = x;
        return false;
      }
      break;
    default:   // Pad, Flip
      if (cut) *cut = x;
      return false;
  }
  return true;
}

// A Float32 ReduceSum over one axis (K) of a product of two strided views: a (batched) GEMM. `a` varies along M (not N), `b`
// along N (not M), both along K; every other axis above 1 is a batch axis.
struct MatMul {
  View a, b;
  size_t m = 0, n = 0, k = 0;
  std::vector<size_t> batch;
  int64_t M = 0, N = 0, K = 0, B = 1;
};

// Whether a 2D block read (cl_intel_subgroup_2d_block_io) can load operand view v, of elements of eb bytes, as a surface
// whose rows run along axis inner (stride 1, cols wide) and step along axis outer (rows high): a 64-byte aligned base (the
// view's offset and the batch strides), a pitch of a multiple of 16 bytes and at least 64, rows of at least 64 bytes.
bool block2d_surface(const MatMul& mm, const View& v, size_t inner, size_t outer, int64_t cols, int64_t rows, int64_t eb = 4) {
  bool ok = v.st[inner] == 1 && v.st[outer] * eb % 16 == 0 && v.st[outer] * eb >= 64 && v.st[outer] >= cols && cols * eb >= 64 &&
            v.off * eb % 64 == 0 && cols * eb < (1 << 24) && rows < (1 << 24);
  for (size_t ax : mm.batch) ok = ok && v.st[ax] * eb % 64 == 0;
  return ok;
}

// vectors (Metal): a product of a matrix and a vector is one too, with M = 1 or N = 1 (its axis is then K's, whose index is 0).
bool match_matmul(const UOp* r, MatMul* mm, const std::unordered_set<const UOp*>* stop = nullptr, const UOp** cut = nullptr, bool vectors = false) {
  if (r->op != Op::ReduceSum || r->dtype != DType::Float32) return false;
  const UOp* p = r->src[0];
  if (p->op != Op::Mul || p->dtype != DType::Float32) return false;
  const Shape& sh = p->shape;
  int kax = -1;
  for (int64_t ax : r->arg) {
    if (sh[static_cast<size_t>(ax)] == 1) continue;
    if (kax >= 0) return false;   // more than one reduced axis
    kax = static_cast<int>(ax);
  }
  if (kax < 0) return false;
  View x, y;
  if (!view_of(p->src[0], &x, stop, cut) || !view_of(p->src[1], &y, stop, cut)) return false;
  std::vector<size_t> ms, ns, bs;
  for (size_t k = 0; k < sh.size(); k++) {
    if (static_cast<int>(k) == kax || sh[k] == 1) continue;
    const bool xs = x.st[k] != 0, ys = y.st[k] != 0;
    if (xs && !ys) ms.push_back(k);
    else if (ys && !xs) ns.push_back(k);
    else bs.push_back(k);
  }
  const size_t K = static_cast<size_t>(kax);
  if (x.st[K] == 0 || y.st[K] == 0 || (ms.empty() && ns.empty())) return false;
  const bool vector = ms.empty() || ns.empty();
  if (vector && !vectors) return false;
  if (ms.empty()) ms.push_back(K);
  if (ns.empty()) ns.push_back(K);
  // More than one axis of one operand only (the query heads of a group over one key head): the longest is M (or N), the others
  // are batch axes, along which the other operand's stride is 0.
  auto longest = [&](std::vector<size_t>& v) {
    size_t best = v[0];
    for (size_t a : v) if (sh[a] > sh[best]) best = a;
    for (size_t a : v) if (a != best) bs.push_back(a);
    v = {best};
  };
  longest(ms);
  longest(ns);
  std::sort(bs.begin(), bs.end());
  mm->a = x;
  mm->b = y;
  mm->m = ms[0];
  mm->n = ns[0];
  mm->k = K;
  mm->batch = bs;
  mm->M = mm->m == K ? 1 : sh[mm->m];
  mm->N = mm->n == K ? 1 : sh[mm->n];
  mm->K = sh[K];
  mm->B = 1;
  for (size_t b : bs) mm->B *= sh[b];
  if (vector) return mm->M * mm->N >= kMetalLanes && mm->K >= 8;
  // A DPAS tile is 8 x 16 x 8; a thinner product is a plain reduction. M from 4 still pays: the rows past M read as zeros
  // (the 2D block reads stop at the surface) and are not stored, and decode attention is M = query heads per KV head (6, 7).
  // Metal's tiles are 8 x 8.
  return mm->M >= 4 && mm->N >= (vectors ? 4 : 16) && mm->K >= 8;
}

// The helper functions of the generated code (C and OpenCL C alike); the Int8 ones only when a node is Int8, so that other
// programs are unchanged.
std::string c_helpers(bool int8) {
  std::ostringstream src;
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
  if (int8) src
      << "static inline int8_t nfc_max_i8(int8_t a, int8_t b) { return a > b ? a : b; }\n"
      << "static inline int8_t nfc_idiv_i8(int8_t a, int8_t b) { return b == 0 ? 0 : (int8_t)(uint8_t)(uint32_t)(a / b); }\n"
      << "static inline int8_t nfc_mod_i8(int8_t a, int8_t b) { return (b == 0 || b == -1) ? 0 : (int8_t)(a % b); }\n"
      << "static inline int8_t nfc_shl_i8(int8_t a, int8_t c) { return (c < 0 || c >= 8) ? 0 : (int8_t)(uint8_t)((uint32_t)a << c); }\n"
      << "static inline int8_t nfc_shr_i8(int8_t a, int8_t c) { return (c < 0 || c >= 8) ? (a < 0 ? -1 : 0) : (int8_t)(a >> c); }\n"
      << "static inline int8_t nfc_wrap8(int64_t v) { return (int8_t)(uint8_t)(uint64_t)v; }\n"
      << "static inline int8_t nfc_f2i8(double v) { if (v != v) return 0; if (v >= 127.0) return 127; if (v <= -128.0) return -128; return (int8_t)v; }\n"
      ;
  return src.str();
}

class Renderer {
 public:
  explicit Renderer(bool dynamic_allowed, bool profile = false, bool hexagon = false, bool opencl = false, bool xmx = false)
      : dyn_requested_(dynamic_allowed), profile_(profile), hex_(hexagon), ix_(hexagon ? "int32_t" : "int64_t"), cl_(opencl), xmx_(xmx) {}
  CProgram run(const std::vector<const UOp*>& roots);
  OpenCLProgram take_opencl() { return std::move(cl_prog_); }
  void set_metal() { mtl_ = true; }   // with opencl: the program in the Metal Shading Language (render_metal)
  // CUDA (render_cuda) goes the way of an OpenCL program without XMX, with its own kernels (cuda_kernel)
  void set_cuda() { cuda_ = true; }
  CudaProgram take_cuda() { return std::move(cuda_prog_); }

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
  std::optional<double> at_zero(const UOp* x) const;
  Idx src_index(const UOp* n, const Idx& idx, KGen& g, std::string* pad_cond);
  std::string cast(const UOp* n, const std::string& a);
  void kernel(const UOp* n, const std::string& out, const char* ctype_name);
  void point(const UOp* n, const std::string& out, const Idx& idx, const std::vector<Dim>& dn, int depth);
  KGen kgen() const { KGen g; g.type = ix_; g.share = cuda_; return g; }
  // Hexagon vectors: `coef` says, for each dimension of n, whether its index advances with the lane (1) or not (0).
  VExpr vexpr(const UOp* n, const Idx& idx, const std::vector<int>& coef, KGen& g);
  VExpr vexpr_op(const UOp* n, const Idx& idx, const std::vector<int>& coef, KGen& g);
  std::vector<int> src_coef(const UOp* n, const std::vector<int>& coef) const;

  // OpenCL (render_opencl): each loop nest is a __kernel; used_ collects the buffers the kernel being generated names.
  bool cl_;
  bool xmx_;
  bool mtl_ = false;   // render_metal: the OpenCL path (cl_) in the Metal Shading Language; xmx_ then means its matmul kernels
  bool cuda_ = false;
  CudaProgram cuda_prog_;
  std::vector<std::vector<const UOp*>> cuda_groups_;   // the kernels in order: a stored node, or elementwise nodes fused into one
  std::unordered_set<const UOp*> unstored_;            // nodes only their own kernel reads: a value in it, no buffer
  bool light(const UOp* u) const;
  void cuda_half(const std::vector<const UOp*>& roots, const std::unordered_set<const UOp*>& is_root);
  void cuda_group(const std::unordered_set<const UOp*>& is_root);
  void cuda_kernel(const std::vector<const UOp*>& group);
  void cuda_elementwise(const std::vector<const UOp*>& group);
  std::string cuda_store(const UOp* m, const Idx& idx, const std::string& v, KGen& g, const std::string& cond = "");
  void cuda_emit(const std::string& label, const std::string& body, int64_t blocks, int threads = 256);
  void cuda_through(const std::vector<const UOp*>& roots);
  std::unordered_map<const UOp*, const UOp*> through_;   // a node stored straight into an output that only moves its elements
  std::string through_index(const UOp* x, const Idx& idx, KGen& g) const;
  // A stage: elementwise nodes that one other kernel reads, at constant offsets in the last two axes. That kernel computes them
  // first, for its block's elements and the ones around them, in the block's shared memory.
  struct Stage {
    std::vector<const UOp*> nodes;
    int64_t lo[2] = {0, 0}, hi[2] = {0, 0};   // how far the kernel reads below and above its own element
  };
  std::unordered_map<const UOp*, Stage> stage_of_;       // the first node of a kernel's group -> its stage
  struct Shared { std::string name, cell; std::string base[2]; int64_t at[2], pitch; const Shape* shape; };
  std::unordered_map<const UOp*, Shared> shared_;        // while a kernel is generated: its stage's nodes in shared memory
  std::function<void(const UOp*, const Idx&, KGen&)> probe_;   // set: elem() reports the stored nodes it would load
  void cuda_stages();
  std::unordered_set<const UOp*> root_, staged_;         // the outputs; the stages' nodes their kernels read
  void cuda_finish(const std::vector<const UOp*>& temps, const ArenaPlan& plan, const std::vector<std::pair<const UOp*, int>>& dup,
                   const std::unordered_map<const UOp*, int>& out_slot);
  MatmulPrecision mm_prec_ = MatmulPrecision::TF32;   // the operands' precision on DPAS
 public:
  void set_matmul_precision(MatmulPrecision p) { mm_prec_ = p; }
  void set_half_inputs(const std::set<std::string>& names) { half_in_ = names; }
  void set_half_outputs(const std::set<int>& roots) { half_out_ = roots; }
 private:
  std::set<std::string> used_;
  std::unordered_set<const UOp*> force_real_;     // matmul operands' bases, stored so the DPAS kernel loads them at strides
  std::set<std::string> half_in_;                 // inputs given in 16 bits (OpenCLOptions::half_inputs)
  std::set<int> half_out_;                        // roots stored in 16 bits (OpenCLOptions::half_outputs)
  std::unordered_set<const UOp*> half_copy_;      // inputs given as outputs whose copy is stored in 16 bits (the input stays Float32)
  std::unordered_set<const UOp*> half_;           // Float32 nodes stored in 16 bits (fp16 or bf16): only 16-bit DPAS products read them
  // A Float32 GEMM operand that other kernels read too (or an input): a 16-bit copy (an identity Reshape stored in half_) that
  // the products whose 2D block reads can load it read instead. shadow_ maps the operand to its copy; owned_ holds the copies.
  std::unordered_map<const UOp*, const UOp*> shadow_;
  std::deque<UOp> owned_;
  std::unordered_set<const UOp*> dual_;
  // Row fusion: an elementwise node -> the reductions along its last axis that only it reads (in order). One kernel with
  // a sub-group per row computes them, then the row. fused_ holds the reductions (no kernel of their own); local_ names
  // the value of one while its row's kernel is generated.
  std::unordered_map<const UOp*, std::vector<const UOp*>> rowfuse_;
  std::unordered_set<const UOp*> fused_;
  std::unordered_map<const UOp*, std::string> local_;
  void cl_row_kernel(const UOp* n, const std::string& out, const std::string& kname, const std::string& label);
  // Flash attention (flash_): a 16-bit product P @ V whose P is a row-fused softmax E / sum, E = exp2((x - max) * c), of x
  // elementwise over the scores S = Q @ K^T, read by nothing else. One kernel computes S, P and the product a block of keys
  // at a time; S and P are never stored (flash_skip_).
  struct Flash {
    const UOp *S, *P, *mx, *sm, *E, *x, *q, *kt, *v;
    MatMul m1, m2;   // S = Q @ K^T, and P @ V
  };
  std::unordered_map<const UOp*, Flash> flash_;
  // Metal: a stored node -> the output that is a reshape of it and has no kernel: the node is stored in the output's buffer.
  std::unordered_map<const UOp*, const UOp*> mtl_out_;
  std::unordered_set<const UOp*> flash_skip_;
  void cl_flash(const UOp* n, const std::string& out, const std::string& kname);   // copies their operand's kernel writes as it stores the operand (no kernel of their own)
  // The 16-bit copy of n that the kernel being generated writes beside n, or "" (then the copy has a kernel of its own).
  std::string dual_buf(const UOp* n) {
    auto sh = shadow_.find(n);
    auto as = mtl_out_.find(n);
    if (sh == shadow_.end() && as != mtl_out_.end()) sh = shadow_.find(as->second);   // n is stored as this output, which has the copy
    if (!cl_ || sh == shadow_.end() || n->op == Op::Var || half_.count(n)) return "";
    dual_.insert(sh->second);
    def_[sh->second] = cur_kernel_;
    used_.insert(buf_.at(sh->second));
    return buf_.at(sh->second);
  }
  // An input's copy is a kernel of its own (it pays when the product reads the operand at least 8 times); any other operand's
  // is written by its own kernel beside it, 2 bytes an element.
  bool shadow_ok(const MatMul& mm, bool a) const {
    const UOp* x = a ? mm.a.base : mm.b.base;
    const int64_t reuse = x->op == Op::Var ? 256 : 16;
    if (mtl_) return (a ? mm.N : mm.M) >= reuse;   // (Metal's products load any strides)
    return a ? (block2d_surface(mm, mm.a, mm.k, mm.m, mm.K, mm.M, 2) || block2d_surface(mm, mm.a, mm.m, mm.k, mm.M, mm.K, 2)) && mm.N >= reuse
             : block2d_surface(mm, mm.b, mm.n, mm.k, mm.N, mm.K, 2) && mm.M >= reuse;
  }
  // The 16-bit copies of the operands in their place, where this product can read them.
  void use_copies(MatMul* mm) const {
    auto sa = shadow_.find(mm->a.base), sb = shadow_.find(mm->b.base);
    const bool ua = sa != shadow_.end() && shadow_ok(*mm, true), ub = sb != shadow_.end() && shadow_ok(*mm, false);
    if (mm->a.base == mm->b.base) {
      if (ua && ub) mm->a.base = mm->b.base = sa->second;
    } else {
      if (ua) mm->a.base = sa->second;
      if (ub) mm->b.base = sb->second;
    }
  }
  std::map<std::string, DType> buf_dtype_;        // o<k> and tmp<t> -> dtype
  std::ostringstream cl_src_;
  std::ostringstream cl_src256_;   // the kernels built with 256 registers (OpenCLKernel::grf256)
  OpenCLProgram cl_prog_;
  void cl_kernel(const UOp* n, const std::string& out);
  bool cl_matmul(const UOp* n, const std::string& out, const std::string& kname, std::ostringstream& o);
  bool matmul_of(const UOp* r, MatMul* mm, const std::unordered_set<const UOp*>* stop = nullptr, const UOp** cut = nullptr) const { return match_matmul(r, mm, stop, cut, mtl_); }
  bool mtl_matmul(const UOp* n, const std::string& out, const std::string& kname);
  void mtl_flash(const UOp* n, const std::string& out, const std::string& kname);
  std::string cl_base(const UOp* b);
  std::string cl_params(OpenCLKernel* k, std::string* decls);
  void cl_finish(const std::vector<const UOp*>& temps, const ArenaPlan& plan, const std::vector<std::pair<const UOp*, int>>& dup,
                 const std::unordered_map<const UOp*, int>& out_slot);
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
    if (mtl_ && is_int(to)) return std::string("nfc_f2") + sfx(to) + "(" + a + ")";   // (no double in Metal)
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
  if (!local_.empty()) {
    auto lv = local_.find(n);
    if (lv != local_.end()) return lv->second;
  }
  if (probe_ && real_.count(n)) {
    probe_(n, idx, g);
    return "0";
  }
  auto sm = shared_.find(n);
  if (sm != shared_.end()) {   // in the block's shared memory, where an element outside the tensor is 0
    const Shared& s = sm->second;
    const size_t r = idx.size();
    int64_t at = 0;
    const auto saved = g.conds;
    for (int k = 0; k < 2; k++) {
      const std::string& e = idx[r - 2 + static_cast<size_t>(k)];
      at += (g.split(e).second + s.at[k]) * (k == 0 ? s.pitch : 1);
      const std::string in = g.within(e, (*s.shape)[r - 2 + static_cast<size_t>(k)]);
      g.conds.erase(std::remove_if(g.conds.begin(), g.conds.end(), [&](const auto& c) { return c.first == in; }), g.conds.end());
    }
    const auto inside = std::exchange(g.inside, {});
    const std::string v = g.load(n->dtype, s.name + "[" + s.cell + (at < 0 ? " - " : " + ") + std::to_string(at < 0 ? -at : at) + "]");
    g.inside = inside;
    g.conds = saved;
    return v;
  }
  if (real_.count(n)) {
    last_read_[n] = cur_kernel_;   // kernels are generated in order, so this is the last one that reads n
    used_.insert(buf_.at(n));
    if (half_.count(n)) return "nfc_ld16(((__global ushort*)" + buf_.at(n) + ")[" + flat(idx, dims(n)) + "])";   // not expected: only products read it
    return g.load(n->dtype, buf_.at(n) + "[" + flat(idx, dims(n)) + "]");
  }
  const std::string e = elem_op(n, idx, g);
  if (g.share && n->op != Op::Const && n->op != Op::Var && uses_.at(n) > 1) return g.bind(ctype(n->dtype), e);
  return e;
}

// The indices of an element in shape b from its indices in shape a, both with the same elements in row-major order.
static Idx regroup(const Shape& a, const Idx& idx, const Shape& b, KGen& g) {
  Idx s(b.size(), "0");
  size_t i = 0, j = 0;
  while (i < a.size() || j < b.size()) {
    std::vector<size_t> ga, gb;   // dimensions above 1 with equal products
    int64_t pa = 1, pb = 1;
    do {
      if (pa <= pb && i < a.size()) { if (a[i] > 1) ga.push_back(i); pa *= a[i++]; }
      else if (j < b.size()) { if (b[j] > 1) gb.push_back(j); pb *= b[j++]; }
      else if (i < a.size()) { if (a[i] > 1) ga.push_back(i); pa *= a[i++]; }
      else break;
    } while (pa != pb);
    if (gb.empty()) continue;
    std::string f;
    int64_t st = 1;
    for (size_t k = ga.size(); k-- > 0;) {
      const std::string t = st == 1 ? idx[ga[k]] : "(" + idx[ga[k]] + ") * " + std::to_string(st);
      f = f.empty() ? t : t + " + " + f;
      st *= a[ga[k]];
    }
    if (ga.size() > 1) f = g.bind("(" + f + ")");
    st = 1;
    for (size_t k = gb.size(); k-- > 0;) {
      const std::string q = g.div(f, st);
      s[gb[k]] = k > 0 ? g.mod(q, b[gb[k]]) : q;
      st *= b[gb[k]];
    }
  }
  return s;
}

// The index of n's source at index `idx` of n (a movement op). For Pad, *pad_cond is the C condition that the index is inside the
// source ("" for another op).
Idx Renderer::src_index(const UOp* n, const Idx& idx, KGen& g, std::string* pad_cond) {
  const UOp* src = n->src[0];
  const size_t r = src->shape.size();
  Idx s(r, "0");
  if (g.share && n->op == Op::Reshape) return regroup(n->shape, idx, src->shape, g);
  if (g.share && (n->op == Op::Shrink || n->op == Op::Pad)) {
    for (size_t k = 0; k < r; k++) s[k] = src->shape[k] == 1 && n->op == Op::Shrink ? "0" : g.add(idx[k], n->op == Op::Pad ? -n->arg[k] : n->arg[k]);
    return s;
  }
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
      // with literal sizes the dimensions match in groups of equal products ([2, 6, 2048, 2048] and [2, 12288, 2048]: 2 | 6
      // 2048 | 2048): only a group that merges or splits computes an index, from its own indices (dividing the flat index
      // of the whole shape costs a division per source dimension, by large non-powers of two)
      bool lit = true;
      for (const Dim& d : dn) lit = lit && d.lit;
      for (const Dim& d : ds) lit = lit && d.lit;
      if (same) {  // only size-1 dimensions came or went: indices carry over
        for (size_t k = 0; k < a.size(); k++) s[b[k].first] = idx[a[k].first];
      } else if (lit) {
        size_t i = 0, j = 0;
        while (i < a.size() || j < b.size()) {
          const size_t i0 = i, j0 = j;
          int64_t pa = 1, pb = 1;
          do {
            if (pa <= pb && i < a.size()) pa *= a[i++].second;
            else if (j < b.size()) pb *= b[j++].second;
            else break;
          } while (pa != pb);
          std::string f;   // the flat index of the group
          int64_t st = 1;
          for (size_t k = i; k-- > i0;) {
            const std::string t = st == 1 ? idx[a[k].first] : "(" + idx[a[k].first] + ") * " + std::to_string(st);
            f = f.empty() ? t : t + " + " + f;
            st *= a[k].second;
          }
          if (i - i0 > 1) f = g.bind(f);
          st = 1;
          for (size_t k = j; k-- > j0;) {
            std::string e = st == 1 ? f : "(" + f + " / " + std::to_string(st) + ")";
            if (k > j0) e = "(" + e + " % " + std::to_string(b[k].second) + ")";
            s[b[k].first] = j - j0 > 1 ? g.bind(e) : e;
            st *= b[k].second;
          }
        }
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

// The value of x when everything it loads is 0, for a few operations that keep zeros (none when it is not known).
std::optional<double> Renderer::at_zero(const UOp* x) const {
  if (local_.count(x)) return std::nullopt;
  if (real_.count(x) || x->op == Op::Var) return 0.0;
  if (x->op == Op::Const) return is_float(x->dtype) ? x->value.f : static_cast<double>(x->value.i);
  if (is_movement(x->op)) return x->op == Op::Pad && at_zero(x->src[0]) != 0.0 ? std::nullopt : at_zero(x->src[0]);
  std::vector<double> v;
  for (const UOp* s : x->src) {
    const std::optional<double> z = at_zero(s);
    if (!z || !std::isfinite(*z)) return std::nullopt;
    v.push_back(*z);
  }
  switch (x->op) {
    case Op::Add: return v[0] + v[1];
    case Op::Sub: return v[0] - v[1];
    case Op::Mul: return v[0] * v[1];
    case Op::Cast: if (v[0] == 0) return x->dtype == DType::Float32 || x->dtype == DType::Float64 ? v[0] : 0.0; break;
    case Op::And: if (v[0] == 0 || v[1] == 0) return 0.0; break;
    default: break;
  }
  return std::nullopt;
}

std::string Renderer::movement(const UOp* n, const Idx& idx, KGen& g) {
  std::string cond;
  const Idx s = src_index(n, idx, g, &cond);
  if (n->op == Op::Pad && g.share) {
    const size_t outer = g.conds.size();
    std::string own;
    for (size_t k = 0; k < idx.size(); k++) {
      if (n->arg[k] == 0 && n->arg[idx.size() + k] == 0) continue;
      // A shifted copy (the Pad of a Shrink) is 0 where the element it would load is outside the Shrink's source: said of that
      // element, the condition is the same for every tap that loads it.
      std::string at = s[k];
      int64_t size = n->src[0]->shape[k];
      const UOp* cut = n->src[0];
      if (cut->op == Op::Shrink && !real_.count(cut) &&
          ((n->arg[k] == 0 && cut->arg[k] + size == cut->src[0]->shape[k]) || (n->arg[idx.size() + k] == 0 && cut->arg[k] == 0))) {
        at = g.add(at, cut->arg[k]);
        size = cut->src[0]->shape[k];
      }
      const std::string in = g.within(at, size);
      g.conds.push_back({in, g.split(at).first});
      own += (own.empty() ? "" : " && ") + in;
    }
    const std::string v = elem(n->src[0], s, g);
    g.conds.resize(outer);
    // outside, the loads give 0: when what is computed from them is then 0 too, there is nothing to choose
    const std::optional<double> z = at_zero(n->src[0]);
    if (own.empty() || (z && *z == 0 && !std::signbit(*z))) return v;
    return "((" + own + ") ? " + v + " : " + lit(Scalar::from_int(n->dtype, 0)) + ")";
  }
  if (n->op == Op::Pad) return "((" + cond + ") ? " + elem(n->src[0], s, g) + " : " + lit(Scalar::from_int(n->dtype, 0)) + ")";
  return elem(n->src[0], s, g);
}

std::string Renderer::elem_op(const UOp* n, const Idx& idx, KGen& g) {
  const DType dt = n->dtype;
  const std::string T = ctype(dt);
  if (n->op == Op::Const) return lit(n->value);
  if (n->op == Op::Var) {
    const std::string in = "in_" + std::to_string(in_index_.at(n->name));
    used_.insert(in);
    if (half_.count(n)) return g.load(n->dtype, std::string(cuda_ ? "nfc_ld16(((const __half*)" : "nfc_ld16(((__global const ushort*)") + in + ")[" + flat(idx, dims(n)) + "])");   // a half input
    return g.load(n->dtype, in + "[" + flat(idx, dims(n)) + "]");
  }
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
      if (cl_) {   // OpenCL C: rint for nearbyint; a Float32 op in float (sqrt correctly rounded: -cl-fp32-correctly-rounded-divide-sqrt)
        if (n->op == Op::Round) f = "rint";
        if (mtl_ && n->op == Op::Expm1) f = "nfc_expm1";
        if (mtl_ && n->op == Op::Log1p) f = "nfc_log1p";
        if (cuda_ && dt == DType::Float32) return "((float)" + std::string(f) + "f((float)(" + S(0) + ")))";
        if (dt == DType::Float32) return "((float)" + std::string(f) + "((float)(" + S(0) + ")))";
      }
      return "((" + T + ")" + f + "((double)(" + S(0) + ")))";  // in double, rounded, like the interpreter
    }
    case Op::CmpLt: { std::string a = S(0), b = S(1); return "((uint8_t)((" + a + ") < (" + b + ")))"; }
    case Op::CmpNe: { std::string a = S(0), b = S(1); return "((uint8_t)((" + a + ") != (" + b + ")))"; }
    case Op::Where: { std::string c = S(0), a = S(1), b = S(2); return "((" + c + ") ? (" + a + ") : (" + b + "))"; }
    case Op::Cast: return cast(n, S(0));
    default: {
      if (hex_ && n->op == Op::Atan2) throw Error("render_hexagon: Atan2 needs libm, which a freestanding Hexagon program does not have");
      std::string a = S(0), b = S(1);
      if (mtl_ && n->op == Op::Atan2) return "atan2(" + a + ", " + b + ")";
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
  const bool h = half_.count(n) > 0 || half_copy_.count(n) > 0;   // stored in 16 bits
  const std::string store = h ? std::string(cuda_ ? "((__half*)" : "((__global ushort*)") + out + ")[" + flat(idx, dn) + "]" : out + "[" + flat(idx, dn) + "]";
  auto put = [&](const std::string& v) { return h ? "nfc_st16(" + v + ")" : v; };
  if (!is_reduce(n->op)) {
    KGen g = kgen();
    std::string v = elem_op(n, idx, g);
    for (const std::string& s : g.stmts) o << pad(depth) << s << "\n";
    const std::string d = dual_buf(n);
    if (!d.empty())
      o << pad(depth) << "{ const float nfc_v = " << v << "; " << store << " = nfc_v; ((__global ushort*)" << d << ")[" << flat(idx, dn)
        << "] = nfc_st16(nfc_v); }\n";
    else
      o << pad(depth) << store << " = " << put(v) << ";\n";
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
  const std::string d = dual_buf(n);
  if (!d.empty()) o << pad(depth + 1) << "((__global ushort*)" << d << ")[" << flat(idx, dn) << "] = nfc_st16(acc);\n";
  o << pad(depth) << store << " = " << put("acc") << "; }\n";
}

void Renderer::kernel(const UOp* n, const std::string& out, const char*) {
  if (cl_) {
    cl_kernel(n, out);
    return;
  }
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
  // A reduction on the host whose innermost output dimension is long: the reduction loops go outside it, so that the loop over that
  // dimension accumulates a row of outputs at once (a matmul reads B and writes C along their rows, and the compiler can vectorize
  // the loop). Each output element still sees the same terms in the same order, starting from the first one (`first` below), so the
  // values are the plain loop's bit for bit.
  bool inter = false;
  std::vector<size_t> rloops;
  Idx isidx;
  if (!hex_ && !vec && !cl_ && is_reduce(n->op) && R > 0 && dn[L].lit && dn[L].val >= 8 && !half_.count(n) && !half_copy_.count(n) &&
      dual_buf(n).empty()) {
    isidx = reduce_index(n, idx, dims(n->src[0]), &rloops);
    inter = !rloops.empty();
  }
  for (size_t k = 0; k < R; k++) {
    if (dn[k].one() || (vec && k == L) || (inter && k == L)) continue;
    o << pad(depth++) << "for (" << ix_ << " " << idx[k] << " = 0; " << idx[k] << " < " << dn[k].expr << "; " << idx[k] << "++) {\n";
  }
  if (inter) {
    const std::vector<Dim> ds = dims(n->src[0]);
    KGen g = kgen();
    const std::string v = elem(n->src[0], isidx, g);
    const std::string T = ctype(n->dtype);
    const std::string slot = out + "[" + flat(idx, dn) + "]";
    int d2 = depth;
    std::string first;
    for (size_t ax : rloops) {
      o << pad(d2++) << "for (" << ix_ << " r" << ax << " = 0; r" << ax << " < " << ds[ax].expr << "; r" << ax << "++) {\n";
      first += (first.empty() ? "" : " && ") + std::string("r") + std::to_string(ax) + " == 0";
    }
    const std::string add = alu2(n->op == Op::ReduceSum ? Op::Add : Op::Max, n->dtype, slot, "v");
    for (const char* kind : {"first", "next"}) {
      o << pad(d2) << (kind[0] == 'f' ? "if (" + first + ") {\n" : std::string("} else {\n"));
      o << pad(d2 + 1) << "for (" << ix_ << " " << idx[L] << " = 0; " << idx[L] << " < " << dn[L].expr << "; " << idx[L] << "++) {\n";
      for (const std::string& st : g.stmts) o << pad(d2 + 2) << st << "\n";
      o << pad(d2 + 2) << T << " v = " << v << ";\n";
      o << pad(d2 + 2) << slot << " = " << (kind[0] == 'f' ? "v" : add) << ";\n";
      o << pad(d2 + 1) << "}\n";
    }
    o << pad(d2) << "}\n";
    for (size_t k = 0; k < rloops.size(); k++) o << pad(--d2) << "}\n";
  } else if (vec) {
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
  for (size_t k = 0; k < R; k++) if (!dn[k].one() && !(vec && k == L) && !(inter && k == L)) o << pad(--depth) << "}\n";
  o << "  }\n";
  if (profile_) o << "  nfc_prof_e[" << cur_kernel_ << "] = nfc_now_us();\n";
  prog_.kernels++;
}

// ---- OpenCL ----

std::string cl_type(DType d) { return ctype(d); }   // the C names are typedefs in the OpenCL prelude

// The pointer of a matmul operand's base in the kernel being generated ("" when it is not stored).
std::string Renderer::cl_base(const UOp* b) {
  if (b->op == Op::Var) {
    const std::string in = "in_" + std::to_string(in_index_.at(b->name));
    used_.insert(in);
    return in;
  }
  if (!real_.count(b)) return "";
  last_read_[b] = cur_kernel_;
  used_.insert(buf_.at(b));
  return buf_.at(b);
}

// OpenCL C's pointers in Metal's address space.
static std::string metal_device(std::string t) {
  for (size_t p = 0; (p = t.find("__global ", p)) != std::string::npos;) t.replace(p, 9, "device ");
  for (size_t p = 0; (p = t.find(" restrict", p)) != std::string::npos;) t.erase(p, 9);
  return t;
}

// The parameter list of a kernel from used_ (inputs, outputs, then the arena when an intermediate is named), and the
// declarations of the intermediates' pointers into the arena. Fills k->args.
std::string Renderer::cl_params(OpenCLKernel* k, std::string* decls) {
  const int ni = static_cast<int>(inputs_.size()), no = static_cast<int>(prog_.outputs.size());
  std::vector<std::pair<int, std::string>> params;
  bool arena = false;
  std::ostringstream d;
  for (const std::string& b : used_) {
    if (b.rfind("in_", 0) == 0) {
      const int i = std::stoi(b.substr(3));
      params.push_back({i, "__global const " + cl_type(inputs_[static_cast<size_t>(i)].dtype) + "* restrict " + b});
    } else if (b[0] == 'o') {
      params.push_back({ni + std::stoi(b.substr(1)), "__global " + cl_type(buf_dtype_.at(b)) + "* " + b});
    } else {   // tmp<t>
      arena = true;
      const std::string T = cl_type(buf_dtype_.at(b));
      d << "  __global " << T << "* " << b << " = (__global " << T << "*)(arena + NFC_OFF" << b.substr(3) << ");\n";
    }
  }
  if (arena) params.push_back({ni + no, "__global uchar* arena"});
  std::sort(params.begin(), params.end());
  std::string out;
  if (mtl_) {   // the same list with Metal's address space, each at the buffer index of its position
    if (params.size() > 31) throw Error("render_metal: a kernel needs " + std::to_string(params.size()) + " buffers, and Metal has 31");
    for (const auto& pr : params) {
      out += (out.empty() ? "" : ", ") + metal_device(pr.second) + " [[buffer(" + std::to_string(k->args.size()) + ")]]";
      k->args.push_back(pr.first);
    }
    *decls = metal_device(d.str());
    return out;
  }
  for (const auto& pr : params) {
    out += (out.empty() ? "" : ", ") + pr.second;
    k->args.push_back(pr.first);
  }
  *decls = d.str();
  return out;
}

// A DPAS GEMM kernel for n when it is a matmul whose operands' bases are stored; false otherwise (n is then a plain reduction).
//
// Work-group: 4 sub-groups of 16 lanes along N; each sub-group computes a 32 x 32 tile of C as 4 x 2 accumulators of 8 x 16
// (float8 per lane: lane = column, element = row). Per K step of 8, lane l loads A rows m0 + 8 tm + 2 e + l / 8 at k0 + l % 8
// (the tf32 A layout: float4, element e) and B column n0 + 16 tn + l at k0 .. k0 + 7 (float8). A row of C depends only on
// that row of A and a column only on that column of B, so rows and columns past the edge are clamped to the last one and
// their results are not stored; a K tail zeroes A past K.
bool Renderer::cl_matmul(const UOp* n, const std::string& out, const std::string& kname, std::ostringstream& o) {
  MatMul mm;
  if (!matmul_of(n, &mm, &real_)) return false;
  if (mm.a.base->op != Op::Var && !real_.count(mm.a.base)) return false;
  if (mm.b.base->op != Op::Var && !real_.count(mm.b.base)) return false;
  use_copies(&mm);
  const std::string pa = cl_base(mm.a.base), pb = cl_base(mm.b.base);
  used_.insert(out);
  OpenCLKernel k;
  k.name = kname;
  k.xmx = true;
  k.flops = 2.0 * static_cast<double>(mm.M) * static_cast<double>(mm.N) * static_cast<double>(mm.K) * static_cast<double>(mm.B);
  const bool k16 = mm_prec_ != MatmulPrecision::TF32;   // bf16 or fp16 operands: 8 x 16 x 16 instructions
  k.label = std::string(mm_prec_ == MatmulPrecision::BF16 ? "matmul[xmx bf16] " : mm_prec_ == MatmulPrecision::FP16 ? "matmul[xmx fp16] " : "matmul[xmx] ") +
            std::to_string(mm.M) + "x" + std::to_string(mm.N) + "x" + std::to_string(mm.K) +
            (mm.B > 1 ? " (batch " + std::to_string(mm.B) + ")" : "") + " A[m*" + std::to_string(mm.a.st[mm.m]) + " + k*" +
            std::to_string(mm.a.st[mm.k]) + "] B[k*" + std::to_string(mm.b.st[mm.k]) + " + n*" + std::to_string(mm.b.st[mm.n]) + "]";
  const std::string dual = dual_buf(n);   // a 16-bit copy of C stored beside it
  std::string decls;
  const std::string params = cl_params(&k, &decls);
  // C's strides: n's row-major strides (its K axis has size 1)
  std::vector<int64_t> cst(n->shape.size(), 0);
  for (int64_t st = 1, q = static_cast<int64_t>(n->shape.size()); q-- > 0;) {
    cst[static_cast<size_t>(q)] = st;
    st *= n->shape[static_cast<size_t>(q)];
  }
  // The tiles: a sub-group computes TM x TN DPAS tiles (8 x 16 each) of C, a work-group WGM x WGN sub-groups.
  // NFCUOP_OPENCL_GEMM=TM,TN,WGM,WGN overrides them (experiments; more than 8 tiles needs 256 registers, NFCUOP_OPENCL_FLAGS).
  // tf32 runs as fast with 4 x 2 tiles in 128 registers as with any larger tile; the 16-bit products reach about 15% more
  // with 4 x 4 tiles in 256 registers (B60, the 2048 x 8960 x 1536 projections of a layer).
  int TM = 4, TN = 2, WGM = 1, WGN = 4;
  if (k16) TN = 4, WGM = 2, WGN = 2;
  // Few rows (decode: a row per draw): the default's 64 x 128 work-group tile leaves most of the product's columns to few
  // work-groups and re-reads B per 64 rows. Thin column tiles over more work-groups, and the rows in one work-group, did
  // better on the B60 with 16-bit operands (x @ w^T, Qwen2 1.5B and 7B projections and lm_head; within 8% of each shape's
  // best tile): at 128 rows q/o_proj 42 -> 22 us, down_proj 230 -> 144, lm_head 3.3 -> 2.2 ms.
  if (k16 && mm.M <= 128) {
    if (mm.M <= 8) TM = 1, TN = 1, WGM = 1, WGN = 4;
    else if (mm.M <= 32) TM = 2, TN = 1, WGM = 2, WGN = 2;
    else if (mm.M <= 64) TM = 2, TN = 1, WGM = 4, WGN = 1;
    else TM = 4, TN = 1, WGM = 4, WGN = 1;
  }
  if (const char* g = std::getenv("NFCUOP_OPENCL_GEMM")) std::sscanf(g, "%d,%d,%d,%d", &TM, &TN, &WGM, &WGN);
  k.grf256 = TM * TN > 8;
  const std::string IX = ix_;
  auto L = [](int64_t v) { return std::to_string(v); };
  const int64_t sAm = mm.a.st[mm.m], sAk = mm.a.st[mm.k], sBn = mm.b.st[mm.n], sBk = mm.b.st[mm.k];
  const int64_t K8 = mm.K / 8 * 8;
  // B contiguous along K (x @ w^T: both operands K-major): a lane would gather its column from 8 addresses in another row than its
  // neighbours'. A 2D block read with transpose (cl_intel_subgroup_2d_block_io) loads the 16 x 8 block of B^T for the sub-group in
  // one message, lane = n and element = k, zero past the edges. It needs a base aligned to 64 bytes (every buffer and arena slot
  // is; the view's offset and batch strides must keep it), a pitch that is a multiple of 16 bytes and rows of at least 64 bytes.
  bool block2d = !k16 && sBk == 1 && sBn >= 16 && sBn % 4 == 0 && mm.K >= 16 && mm.b.off % 16 == 0 && mm.N <= (1 << 24) && mm.K <= (1 << 22);
  for (size_t ax : mm.batch) block2d = block2d && mm.b.st[ax] % 16 == 0;
  // A contiguous along K and B along N: 2D block reads (no transpose) give the DPAS layouts directly, one message per tile,
  // zero past the matrix's edges (so the K tail needs no mask). As probed on the B60, with the coordinate (x, y) = (column,
  // row): 32b_8r8x1c gives element i = [2i + l/8][l%8] (the tf32 A tile), 32b_8r16x1c element i = [i][l] (the 16-bit A
  // tile; the tf32 B tile) and 32b_16r16x1c element j = [j][l] (the 16-bit B tile). The surface: a 64-byte aligned base
  // (the view's offset and the batch strides in multiples of 16 floats), a pitch of a multiple of 16 bytes, at least 64.
  // operands and result stored in 16 bits (half_): loaded with the 16-bit block reads, no conversion
  const bool hA = half_.count(mm.a.base) > 0, hB = half_.count(mm.b.base) > 0, hC = half_.count(n) > 0;
  const bool a2d = block2d_surface(mm, mm.a, mm.k, mm.m, mm.K, mm.M, hA ? 2 : 4), b2d = block2d_surface(mm, mm.b, mm.n, mm.k, mm.N, mm.K, hB ? 2 : 4);
  // a 16-bit A contiguous along M: a transposed 32-bit read of its pairs (16 rows of k, 8 pairs of m) is two A tiles, lane = k
  const bool aT16 = k16 && hA && !a2d && block2d_surface(mm, mm.a, mm.m, mm.k, mm.M, mm.K, 2);
  // a 16-bit B contiguous along K (x @ w^T, w a 16-bit input): a transposed 32-bit read of its pairs (16 rows of n, 8 pairs of
  // k) is the B tile itself, lane = n, element j = rows 2j and 2j + 1
  const bool bT16 = k16 && hB && !b2d && block2d_surface(mm, mm.b, mm.k, mm.n, mm.K, mm.N, 2);
  if ((hA && !a2d && !aT16) || (hB && !b2d && !bT16)) throw Error("render_opencl: a 16-bit operand without a 2D block read");
  // 16-bit operands the other way round (A contiguous along M, B along K): transposed 2D block reads of 16 rows x 8 columns
  // give lane = row, element = column, i.e. lane = k and element = m for A, lane = n and element = k for B (two per tile).
  const bool aT2d = k16 && !a2d && !hA && block2d_surface(mm, mm.a, mm.m, mm.k, mm.M, mm.K);
  const bool bT2d = k16 && !b2d && !hB && block2d_surface(mm, mm.b, mm.k, mm.n, mm.K, mm.N);
  // A^T through transposed reads: 2 x 4 tiles in work-groups of 4 x 1 sub-groups ran the 2048 x 128 x 12288 products of the
  // attention backward (dV and dK, A the [T, T] probabilities) at 19-21 TFLOPS on the B60, against 10-16 with 4 x 4 in 2 x 2
  if ((aT2d || aT16) && !std::getenv("NFCUOP_OPENCL_GEMM")) TM = 2, TN = 4, WGM = 4, WGN = 1;
  if (aT16 && TM % 2) throw Error("render_opencl: a 16-bit A^T needs an even number of row tiles");
  k.grf256 = TM * TN > 8;
  if (block2d) k.label += " [2d]";
  if (a2d || b2d || aT2d || aT16 || bT2d || bT16)
    k.label += std::string(" [2d") + (a2d ? " A" : aT2d || aT16 ? " A^T" : "") + (b2d ? " B" : bT2d || bT16 ? " B^T" : "") + "]";
  if (hA || hB || hC) k.label += std::string(" [h") + (hA ? " A" : "") + (hB ? " B" : "") + (hC ? " C" : "") + "]";
  o << "__attribute__((intel_reqd_sub_group_size(16)))\n__kernel void " << kname << "(" << params << ") {  /* " << k.label << " */\n" << decls;
  o << "  const int l = get_sub_group_local_id();\n";
  o << "  const " << IX << " n0 = (" << IX << ")get_group_id(0) * " << 16 * TN * WGN << " + (" << IX << ")(get_sub_group_id() % " << WGN << ") * " << 16 * TN << ";\n";
  o << "  const " << IX << " m0 = (" << IX << ")get_group_id(1) * " << 8 * TM * WGM << " + (" << IX << ")(get_sub_group_id() / " << WGN << ") * " << 8 * TM << ";\n";
  o << "  " << IX << " oa = " << mm.a.off << ", ob = " << mm.b.off << ", oc = 0;\n";
  if (!mm.batch.empty()) {
    o << "  " << IX << " bt = (" << IX << ")get_group_id(2);\n";
    for (auto it = mm.batch.rbegin(); it != mm.batch.rend(); ++it) {
      const size_t ax = *it;
      o << "  { const " << IX << " q = bt % " << n->shape[ax] << "; bt /= " << n->shape[ax] << "; oa += q * " << mm.a.st[ax]
        << "; ob += q * " << mm.b.st[ax] << "; oc += q * " << cst[ax] << "; }\n";
    }
  }
  auto ty = [](bool h) { return std::string(h ? "ushort" : "float"); };
  o << "  const __global " << ty(hA) << "* A = (const __global " << ty(hA) << "*)" << pa << " + oa;\n  const __global " << ty(hB) << "* B = (const __global "
    << ty(hB) << "*)" << pb << " + ob;\n  __global " << ty(hC) << "* C = (__global " << ty(hC) << "*)" << out << " + oc;\n";
  if (!dual.empty()) o << "  __global ushort* D = (__global ushort*)" << dual << " + oc;\n";
  o << "  const " << IX << " kl = (" << IX << ")(l & 7), lr = (" << IX << ")(l >> 3);\n";
  for (int tm = 0; tm < TM; tm++)
    for (int e = 0; e < 4; e++)
      o << "  const " << IX << " ra" << tm << e << " = min(m0 + " << 8 * tm + 2 * e << " + lr, (" << IX << ")" << mm.M - 1 << ") * " << sAm << ";\n";
  for (int tn = 0; tn < TN; tn++)
    o << "  const " << IX << " cb" << tn << " = min(n0 + " << 16 * tn << " + (" << IX << ")l, (" << IX << ")" << mm.N - 1 << ") * " << sBn << ";\n";
  for (int tm = 0; tm < TM; tm++)
    for (int tn = 0; tn < TN; tn++) o << "  float8 c" << tm << tn << " = 0.0f;\n";
  if (k16) {
    // 16-bit operands, converted from float as they are loaded (round to nearest even), K in steps of 16. A lane holds
    // column k0 + l of an 8-row A tile (short8, element i = row i) and column n of a 16-row B tile, two rows per int
    // (int8, element j = rows 2j (low half) and 2j + 1), so adjacent lanes read adjacent addresses when A is K-major and
    // B N-major.
    const std::string cv = mm_prec_ == MatmulPrecision::BF16 ? "nfc_bf16" : "nfc_f16";
    const std::string mad = mm_prec_ == MatmulPrecision::BF16 ? "intel_sub_group_bf16_bf16_matrix_mad_k16" : "intel_sub_group_f16_f16_matrix_mad_k16";
    for (int tm = 0; tm < TM; tm++)
      for (int i = 0; i < 8; i++)
        o << "  const " << IX << " rm" << tm << i << " = min(m0 + " << 8 * tm + i << ", (" << IX << ")" << mm.M - 1 << ") * " << sAm << ";\n";
    const int64_t K16 = mm.K / 16 * 16;
    auto step = [&](bool tail) {
      const std::string in = "    ";
      if (tail) o << in << "const int kin = k0 + l < " << mm.K << ";\n" << in << "const " << IX << " ka = (kin ? k0 + l : 0) * " << sAk << ";\n";
      else o << in << "const " << IX << " ka = (k0 + l) * " << sAk << ";\n";
      for (int tm = 0; tm < TM; tm++) {
        if (a2d && hA) {
          o << in << "ushort8 ua" << tm << ";\n" << in << "intel_sub_group_2d_block_read_16b_8r16x1c((__global void*)A, " << mm.K * 2 << ", " << mm.M << ", "
            << sAm * 2 << ", (int2)((int)k0, (int)(m0 + " << 8 * tm << ")), (private ushort*)&ua" << tm << ");\n";
          o << in << "const short8 a" << tm << " = as_short8(ua" << tm << ");\n";
          continue;
        }
        if (a2d) {
          o << in << "uint8 ua" << tm << ";\n" << in << "intel_sub_group_2d_block_read_32b_8r16x1c((__global void*)A, " << mm.K * 4 << ", " << mm.M << ", "
            << sAm * 4 << ", (int2)((int)k0, (int)(m0 + " << 8 * tm << ")), (private uint*)&ua" << tm << ");\n";
          o << in << "const short8 a" << tm << " = as_short8((ushort8)(";
          for (int i = 0; i < 8; i++) o << (i ? ", " : "") << cv << "(as_float(ua" << tm << ".s" << i << "))";
          o << "));\n";
          continue;
        }
        if (aT16) {
          if (tm % 2 == 0)
            o << in << "uint8 ua" << tm << ";\n" << in << "intel_sub_group_2d_block_read_transpose_32b_16r8x1c((__global void*)A, " << mm.M * 2 << ", "
              << mm.K << ", " << sAk * 2 << ", (int2)((int)((m0 + " << 8 * tm << ") / 2), (int)k0), (private uint*)&ua" << tm << ");\n";
          o << in << "const short8 a" << tm << " = as_short8(ua" << tm - tm % 2 << (tm % 2 ? ".hi" : ".lo") << ");\n";
          continue;
        }
        if (aT2d) {
          o << in << "uint8 ua" << tm << ";\n" << in << "intel_sub_group_2d_block_read_transpose_32b_16r8x1c((__global void*)A, " << mm.M * 4 << ", " << mm.K
            << ", " << sAk * 4 << ", (int2)((int)(m0 + " << 8 * tm << "), (int)k0), (private uint*)&ua" << tm << ");\n";
          o << in << "const short8 a" << tm << " = as_short8((ushort8)(";
          for (int i = 0; i < 8; i++) o << (i ? ", " : "") << cv << "(as_float(ua" << tm << ".s" << i << "))";
          o << "));\n";
          continue;
        }
        o << in << "const short8 a" << tm << " = as_short8((ushort8)(";
        for (int i = 0; i < 8; i++) o << (i ? ", " : "") << cv << "(A[rm" << tm << i << " + ka]" << (tail ? " * (kin ? 1.0f : 0.0f)" : "") << ")";
        o << "));\n";
      }
      static const char* hx = "0123456789abcdef";
      for (int tn = 0; tn < TN; tn++) {
        if (b2d && hB) {   // the VNNI transform packs rows 2j and 2j + 1 of a column into element j
          o << in << "uint8 ub" << tn << ";\n" << in << "intel_sub_group_2d_block_read_transform_16b_16r16x1c((__global void*)B, " << mm.N * 2 << ", "
            << mm.K << ", " << sBk * 2 << ", (int2)((int)(n0 + " << 16 * tn << "), (int)k0), (private uint*)&ub" << tn << ");\n";
          o << in << "const int8 b" << tn << " = as_int8(ub" << tn << ");\n";
          continue;
        }
        if (b2d) {
          o << in << "uint16 ub" << tn << ";\n" << in << "intel_sub_group_2d_block_read_32b_16r16x1c((__global void*)B, " << mm.N * 4 << ", " << mm.K << ", "
            << sBk * 4 << ", (int2)((int)(n0 + " << 16 * tn << "), (int)k0), (private uint*)&ub" << tn << ");\n";
          o << in << "const int8 b" << tn << " = as_int8((ushort16)(";
          for (int j = 0; j < 16; j++) o << (j ? ", " : "") << cv << "(as_float(ub" << tn << ".s" << hx[j] << "))";
          o << "));\n";
          continue;
        }
        if (bT16) {
          o << in << "uint8 ub" << tn << ";\n" << in << "intel_sub_group_2d_block_read_transpose_32b_16r8x1c((__global void*)B, " << mm.K * 2 << ", "
            << mm.N << ", " << sBn * 2 << ", (int2)((int)(k0 / 2), (int)(n0 + " << 16 * tn << ")), (private uint*)&ub" << tn << ");\n";
          o << in << "const int8 b" << tn << " = as_int8(ub" << tn << ");\n";
          continue;
        }
        if (bT2d) {
          for (int h = 0; h < 2; h++)
            o << in << "uint8 ub" << tn << "_" << h << ";\n" << in << "intel_sub_group_2d_block_read_transpose_32b_16r8x1c((__global void*)B, " << mm.K * 4
              << ", " << mm.N << ", " << sBn * 4 << ", (int2)((int)k0 + " << 8 * h << ", (int)(n0 + " << 16 * tn << ")), (private uint*)&ub" << tn << "_" << h
              << ");\n";
          o << in << "const int8 b" << tn << " = as_int8((ushort16)(";
          for (int j = 0; j < 16; j++) o << (j ? ", " : "") << cv << "(as_float(ub" << tn << "_" << j / 8 << ".s" << j % 8 << "))";
          o << "));\n";
          continue;
        }
        o << in << "const int8 b" << tn << " = as_int8((ushort16)(";
        for (int j = 0; j < 16; j++) {
          const std::string kk = tail ? "min(k0 + " + L(j) + ", (" + IX + ")" + L(mm.K - 1) + ")" : "(k0 + " + L(j) + ")";
          o << (j ? ", " : "") << cv << "(B[cb" << tn << " + " << kk << " * " << sBk << "])";
        }
        o << "));\n";
      }
      for (int tm = 0; tm < TM; tm++)
        for (int tn = 0; tn < TN; tn++) o << in << "c" << tm << tn << " = " << mad << "(a" << tm << ", b" << tn << ", c" << tm << tn << ");\n";
    };
    if (K16 > 0) {
      o << "  for (" << IX << " k0 = 0; k0 < " << K16 << "; k0 += 16) {\n";
      step(false);
      o << "  }\n";
    }
    if (mm.K % 16) {
      o << "  {\n    const " << IX << " k0 = " << K16 << ";\n";
      step(true);
      o << "  }\n";
    }
  } else {
  // The loads of one K step of 8 at k0 + 8 h (names suffixed with h), and its 8 DPAS instructions.
  auto loads = [&](int h, bool tail) {
    const std::string in = "    ", H = std::to_string(h), kb = h ? "(k0 + " + L(8 * h) + ")" : "k0";
    if (tail) {
      o << in << "const int kin" << H << " = " << kb << " + kl < " << mm.K << ";\n";
      o << in << "const " << IX << " ka" << H << " = (kin" << H << " ? " << kb << " + kl : 0) * " << sAk << ";\n";
    } else {
      o << in << "const " << IX << " ka" << H << " = (" << kb << " + kl) * " << sAk << ";\n";
    }
    for (int tm = 0; tm < TM; tm++) {
      if (a2d) {
        o << in << "uint4 ua" << tm << "_" << H << ";\n" << in << "intel_sub_group_2d_block_read_32b_8r8x1c((__global void*)A, " << mm.K * 4 << ", " << mm.M << ", "
          << sAm * 4 << ", (int2)((int)" << kb << ", (int)(m0 + " << 8 * tm << ")), (private uint*)&ua" << tm << "_" << H << ");\n";
        o << in << "const float4 a" << tm << "_" << H << " = as_float4(ua" << tm << "_" << H << ");\n";
        continue;
      }
      o << in << "const float4 a" << tm << "_" << H << " = (float4)(";
      for (int e = 0; e < 4; e++) o << (e ? ", " : "") << "A[ra" << tm << e << " + ka" << H << "]";
      o << ")" << (tail ? " * (kin" + H + " ? 1.0f : 0.0f)" : "") << ";\n";
    }
    for (int tn = 0; tn < TN; tn++) {
      const std::string b = "b" + std::to_string(tn) + "_" + H;
      if (b2d) {
        o << in << "uint8 u" << b << ";\n" << in << "intel_sub_group_2d_block_read_32b_8r16x1c((__global void*)B, " << mm.N * 4 << ", " << mm.K
          << ", " << sBk * 4 << ", (int2)((int)(n0 + " << 16 * tn << "), (int)" << kb << "), (private uint*)&u" << b << ");\n";
        o << in << "const float8 " << b << " = as_float8(u" << b << ");\n";
      } else if (block2d) {
        o << in << "uint8 u" << b << ";\n" << in << "intel_sub_group_2d_block_read_transpose_32b_16r8x1c((__global void*)B, " << mm.K * 4 << ", " << mm.N
          << ", " << sBn * 4 << ", (int2)((int)" << kb << ", (int)(n0 + " << 16 * tn << ")), (private uint*)&u" << b << ");\n";
        o << in << "const float8 " << b << " = as_float8(u" << b << ");\n";
      } else if (sBk == 1 && !tail) {
        o << in << "const float8 " << b << " = vload8(0, B + cb" << tn << " + " << kb << ");\n";
      } else {
        o << in << "const float8 " << b << " = (float8)(";
        for (int j = 0; j < 8; j++) {
          const std::string kk = tail ? "min(" + kb + " + " + L(j) + ", (" + IX + ")" + L(mm.K - 1) + ")" : "(" + kb + " + " + L(j) + ")";
          o << (j ? ", " : "") << "B[cb" << tn << " + " << kk << " * " << sBk << "]";
        }
        o << ");\n";
      }
    }
  };
  auto mads = [&](int h) {
    const std::string H = std::to_string(h);
    for (int tm = 0; tm < TM; tm++)
      for (int tn = 0; tn < TN; tn++)
        o << "    c" << tm << tn << " = intel_sub_group_tf32_tf32_matrix_mad_k8(a" << tm << "_" << H << ", b" << tn << "_" << H << ", c" << tm << tn << ");\n";
  };
  // One K step per iteration: unrolling two steps (both steps' loads first) spilled registers at 128 GRF and halved the
  // throughput on the B60.
  if (K8 > 0) {
    o << "  for (" << IX << " k0 = 0; k0 < " << K8 << "; k0 += 8) {\n";
    loads(0, false);
    mads(0);
    o << "  }\n";
  }
  if (mm.K % 8) {
    o << "  {\n    const " << IX << " k0 = " << K8 << ";\n";
    loads(0, true);
    mads(0);
    o << "  }\n";
  }
  }
  for (int tn = 0; tn < TN; tn++) {
    o << "  { const " << IX << " cn = n0 + " << 16 * tn << " + (" << IX << ")l;\n    if (cn < " << mm.N << ") {\n";
    for (int tm = 0; tm < TM; tm++)
      for (int i = 0; i < 8; i++) {
        const std::string at = "(m0 + " + std::to_string(8 * tm + i) + ") * " + std::to_string(cst[mm.m]) + " + cn * " + std::to_string(cst[mm.n]);
        const std::string c = "c" + std::to_string(tm) + std::to_string(tn) + ".s" + std::to_string(i);
        o << "      if (m0 + " << 8 * tm + i << " < " << mm.M << ") { C[" << at << "] = " << (hC ? "nfc_st16(" + c + ")" : c) << ";";
        if (!dual.empty()) o << " D[" << at << "] = nfc_st16(" << c << ");";
        o << " }\n";
      }
    o << "    }\n  }\n";
  }
  o << "}\n\n";
  k.global[0] = (mm.N + 16 * TN * WGN - 1) / (16 * TN * WGN) * 16 * WGN;
  k.global[1] = (mm.M + 8 * TM * WGM - 1) / (8 * TM * WGM) * WGM;
  k.global[2] = mm.B;
  k.local[0] = 16 * WGN;
  k.local[1] = WGM;
  k.local[2] = 1;
  cl_prog_.kernels.push_back(k);
  cl_prog_.xmx_kernels++;
  return true;
}

// A flash attention kernel (flash_). A sub-group takes 16 rows of S (two 8-row DPAS tiles), a work-group 4 sub-groups. Per
// block of 32 keys: S = Q @ K^T for the block (16-bit 2D block reads, DPAS), x from S by the graph's own expression, the
// running row max m (a sub-group max per row), the rows' running sums and products rescaled by E at (old max, new max), and
// p = E at (x, new max), which is already in the layout of a DPAS A tile (lane = key) and goes into O += p @ V. At the end
// O / sum. The division moves from each element of P to the end, and the sum is over blocks: not the unfused kernels'
// bits (NFCUOP_OPENCL_NO_FLASH=1 keeps them).
void Renderer::cl_flash(const UOp* n, const std::string& out, const std::string& kname) {
  const Flash& f = flash_.at(n);
  const MatMul &m1 = f.m1, &m2 = f.m2;
  const char* const saved_ix = ix_;
  struct RestoreIx { const char*& r; const char* v; ~RestoreIx() { r = v; } } restore_ix{ix_, saved_ix};
  ix_ = numel(f.S->shape) <= INT32_MAX && numel(n->shape) <= INT32_MAX ? "int32_t" : "int64_t";
  const std::string IX = ix_;
  auto L = [](int64_t v) { return std::to_string(v); };
  used_.clear();
  used_.insert(out);
  for (const UOp* u : {f.S, f.P, f.mx, f.sm}) def_[u] = cur_kernel_;
  const std::string pq = cl_base(f.q), pk = cl_base(f.kt), pv = cl_base(f.v);
  const std::string dual = dual_buf(n);
  const bool hC = half_.count(n) > 0;
  const int TN = static_cast<int>(m2.N / 16);
  // 8 rows a sub-group (TMF tiles of 8), 16 * U keys a block, WG sub-groups a work-group; NFCUOP_OPENCL_FLASH=TMF,U,WG overrides
  // them (experiments). On the B60, the attention of a Qwen2.5-1.5B layer (12288 x 2048 keys, d 128, batch 2): 1.4 ms with
  // 1, 2, 4; two row tiles (256 registers) 1.5 ms; 64-key blocks 2.0 ms. Q's tiles stay in registers: reloading them every
  // block took 2.4 ms.
  int TMF = 1, U = 2, WG = 4;
  if (const char* e = std::getenv("NFCUOP_OPENCL_FLASH")) std::sscanf(e, "%d,%d,%d", &TMF, &U, &WG);
  const int WR = WG * 8 * TMF;
  std::vector<int64_t> cst(n->shape.size());
  for (int64_t st = 1, k = static_cast<int64_t>(cst.size()); k-- > 0;) { cst[static_cast<size_t>(k)] = st; st *= n->shape[static_cast<size_t>(k)]; }
  const std::string mad = mm_prec_ == MatmulPrecision::BF16 ? "intel_sub_group_bf16_bf16_matrix_mad_k16" : "intel_sub_group_f16_f16_matrix_mad_k16";
  std::ostringstream o;
  o << "  const int l = get_sub_group_local_id();\n";
  o << "  const " << IX << " m0 = (" << IX << ")get_group_id(0) * " << WR << " + (" << IX << ")get_sub_group_id() * " << 8 * TMF << ";\n";
  o << "  if (m0 >= " << m1.M << ") return;\n";
  o << "  " << IX << " oa = " << m1.a.off << ", ob = " << m1.b.off << ", ov = " << m2.b.off << ", oc = 0, op = 0;\n";
  if (!m2.batch.empty()) {
    o << "  " << IX << " bt = (" << IX << ")get_group_id(1);\n";
    for (size_t q = m2.batch.size(); q-- > 0;) {
      const size_t a1 = m1.batch[q], a2 = m2.batch[q];
      o << "  { const " << IX << " q = bt % " << n->shape[a2] << "; bt /= " << n->shape[a2] << "; oa += q * " << m1.a.st[a1] << "; ob += q * "
        << m1.b.st[a1] << "; ov += q * " << m2.b.st[a2] << "; oc += q * " << cst[a2] << "; op += q * " << m2.a.st[a2] << "; }\n";
    }
  }
  o << "  const __global ushort* Q = (const __global ushort*)" << pq << " + oa;\n";
  o << "  const __global ushort* KT = (const __global ushort*)" << pk << " + ob;\n";
  o << "  const __global ushort* V = (const __global ushort*)" << pv << " + ov;\n";
  o << "  __global " << (hC ? "ushort" : "float") << "* C = (__global " << (hC ? "ushort" : "float") << "*)" << out << " + oc;\n";
  if (!dual.empty()) o << "  __global ushort* D = (__global ushort*)" << dual << " + oc;\n";
  // the index of P's row of each of the 16 rows, in P's leading axes
  const size_t RP = f.P->shape.size();
  const int64_t KP = f.P->shape.back();
  std::vector<int64_t> pst(RP, 1);
  for (size_t k = RP - 1; k-- > 0;) pst[k] = (k + 2 < RP ? pst[k + 1] * f.P->shape[k + 1] : 1);
  for (int tm = 0; tm < TMF; tm++)
    for (int i = 0; i < 8; i++) {
      const std::string pr = "pr" + L(tm) + L(i);
      o << "  const " << IX << " " << pr << " = (op + (m0 + " << 8 * tm + i << ") * " << m2.a.st[m2.m] << ") / " << KP << ";\n";
      for (size_t k = 0; k + 1 < RP; k++)
        if (f.P->shape[k] > 1)
          o << "  const " << IX << " " << pr << "_" << k << " = " << pr << (pst[k] > 1 ? " / " + L(pst[k]) : "") << " % " << f.P->shape[k] << ";\n";
    }
  auto pidx = [&](int tm, int i, const std::string& j) {
    Idx idx(RP, "0");
    for (size_t k = 0; k + 1 < RP; k++) if (f.P->shape[k] > 1) idx[k] = "pr" + L(tm) + L(i) + "_" + L(k);
    idx[RP - 1] = j;
    return idx;
  };
  for (int tm = 0; tm < TMF; tm++) {
    o << "  float8 mx" << tm << " = -INFINITY, ls" << tm << " = 0.0f;\n";
    for (int tn = 0; tn < TN; tn++) o << "  float8 o" << tm << tn << " = 0.0f;\n";
  }
  const int64_t sAm = m1.a.st[m1.m], sBk = m1.b.st[m1.k], sVk = m2.b.st[m2.k];
  // Q's tiles stay in registers (K / 16 per 8 rows)
  for (int tm = 0; tm < TMF; tm++)
    for (int64_t kk = 0; kk < m1.K / 16; kk++)
      o << "  ushort8 qa" << tm << "_" << kk << ";\n  intel_sub_group_2d_block_read_16b_8r16x1c((__global void*)Q, " << m1.K * 2 << ", " << m1.M << ", " << sAm * 2
        << ", (int2)(" << 16 * kk << ", (int)(m0 + " << 8 * tm << ")), (private ushort*)&qa" << tm << "_" << kk << ");\n";
  o << "  for (" << IX << " j0 = 0; j0 < " << m2.K << "; j0 += " << 16 * U << ") {\n";
  for (int tm = 0; tm < TMF; tm++)
    for (int u = 0; u < U; u++) o << "    float8 s" << tm << u << " = 0.0f;\n";
  for (int64_t kk = 0; kk < m1.K / 16; kk++) {
    for (int u = 0; u < U; u++)
      o << "    { uint8 ub; intel_sub_group_2d_block_read_transform_16b_16r16x1c((__global void*)KT, " << m1.N * 2 << ", " << m1.K << ", " << sBk * 2
        << ", (int2)((int)(j0 + " << 16 * u << "), " << 16 * kk << "), (private uint*)&ub);"
        << [&] { std::string e; for (int tm = 0; tm < TMF; tm++) e += " s" + L(tm) + L(u) + " = " + mad + "(as_short8(qa" + L(tm) + "_" + L(kk) + "), as_int8(ub), s" + L(tm) + L(u) + ");"; return e; }()
        << " }\n";
  }
  for (int u = 0; u < U; u++) o << "    const " << IX << " jj" << u << " = j0 + " << 16 * u << " + l;\n";
  // x from S
  for (int tm = 0; tm < TMF; tm++)
    for (int u = 0; u < U; u++)
      for (int i = 0; i < 8; i++) {
        local_[f.S] = "sv";
        KGen g = kgen();
        const std::string v = elem(f.x, pidx(tm, i, "jj" + L(u)), g);
        local_.erase(f.S);
        o << "    { const float sv = s" << tm << u << ".s" << i << ";";
        for (const std::string& st2 : g.stmts) o << " " << st2;
        o << " s" << tm << u << ".s" << i << " = " << v << "; }\n";
      }
  // E at (a, b): the graph's expression with x = a and max = b
  auto E = [&](int tm, int i, const std::string& a, const std::string& b) {
    local_[f.x] = a;
    local_[f.mx] = b;
    KGen g = kgen();
    std::string v = elem(f.E, pidx(tm, i, "jj0"), g);
    local_.erase(f.x);
    local_.erase(f.mx);
    std::string pre;
    for (const std::string& st2 : g.stmts) pre += st2 + " ";
    return std::make_pair(pre, v);
  };
  for (int tm = 0; tm < TMF; tm++)
    for (int i = 0; i < 8; i++) {
      const std::string si = ".s" + L(i);
      o << "    {\n      const float mo = mx" << tm << si << ", mn = fmax(mo, " << "sub_group_reduce_max(" << [&] { std::string e = "s" + L(tm) + "0" + si; for (int u = 1; u < U; u++) e = "fmax(" + e + ", s" + L(tm) + L(u) + si + ")"; return e; }()
        << "));\n      mx" << tm << si << " = mn;\n      const float mu = mn == -INFINITY ? 0.0f : mn;\n";
      const auto al = E(tm, i, "mo", "mu");
      o << "      " << al.first << "const float al = " << al.second << ";\n      ls" << tm << si << " *= al;";
      for (int tn = 0; tn < TN; tn++) o << " o" << tm << tn << si << " *= al;";
      o << "\n";
      for (int u = 0; u < U; u++) {
        const auto pe = E(tm, i, "xv", "mu");
        o << "      { const float xv = s" << tm << u << si << "; " << pe.first << "const float p = " << pe.second << "; ls" << tm << si << " += p; s" << tm << u
          << si << " = p; }\n";
      }
      o << "    }\n";
    }
  for (int tm = 0; tm < TMF; tm++)
    for (int u = 0; u < U; u++) {
      o << "    const short8 ap" << tm << u << " = as_short8((ushort8)(";
      for (int i = 0; i < 8; i++) o << (i ? ", " : "") << "nfc_st16(s" << tm << u << ".s" << i << ")";
      o << "));\n";
    }
  for (int u = 0; u < U; u++)
    for (int tn = 0; tn < TN; tn++) {
      o << "    { uint8 ub; intel_sub_group_2d_block_read_transform_16b_16r16x1c((__global void*)V, " << m2.N * 2 << ", " << m2.K << ", " << sVk * 2
        << ", (int2)(" << 16 * tn << ", (int)(j0 + " << 16 * u << ")), (private uint*)&ub);";
      for (int tm = 0; tm < TMF; tm++) o << " o" << tm << tn << " = " << mad << "(ap" << tm << u << ", as_int8(ub), o" << tm << tn << ");";
      o << " }\n";
    }
  o << "  }\n";
  for (int tm = 0; tm < TMF; tm++)
    for (int i = 0; i < 8; i++) {
      o << "  { const float lr = sub_group_reduce_add(ls" << tm << ".s" << i << ");";
      for (int tn = 0; tn < TN; tn++) {
        const std::string at = "(m0 + " + L(8 * tm + i) + ") * " + L(cst[m2.m]) + " + (" + L(16 * tn) + " + l) * " + L(cst[m2.n]);
        const std::string val = "o" + L(tm) + L(tn) + ".s" + L(i) + " / lr";
        o << " C[" << at << "] = " << (hC ? "nfc_st16(" + val + ")" : val) << ";";
        if (!dual.empty()) o << " D[" << at << "] = nfc_st16(" << val << ");";
      }
      o << " }\n";
    }
  OpenCLKernel k;
  k.name = kname;
  k.xmx = true;
  k.grf256 = TMF > 1;
  k.flops = 2.0 * static_cast<double>(m1.M) * static_cast<double>(m1.B) * (static_cast<double>(m1.N) * m1.K + static_cast<double>(m2.N) * m2.K);
  k.label = std::string(mm_prec_ == MatmulPrecision::BF16 ? "flash[xmx bf16] " : "flash[xmx fp16] ") + L(m1.M) + "x" + L(m2.N) + " keys " + L(m2.K) +
            " d " + L(m1.K) + (m1.B > 1 ? " (batch " + L(m1.B) + ")" : "");
  std::string decls;
  const std::string params = cl_params(&k, &decls);
  (k.grf256 ? cl_src256_ : cl_src_) << "__attribute__((intel_reqd_sub_group_size(16)))\n__kernel void " << kname << "(" << params << ") {  /* "
                                    << k.label << " */\n" << decls << o.str() << "}\n\n";
  k.global[0] = (m1.M + WR - 1) / WR * 16 * WG;
  k.global[1] = m1.B;
  k.local[0] = 16 * WG;
  k.local[1] = 1;
  cl_prog_.kernels.push_back(k);
  cl_prog_.xmx_kernels++;
  prog_.kernel_names.push_back(k.label);
  prog_.kernels++;
}

// A row-fused kernel (rowfuse_): a sub-group per row of n (all its axes but the last). Each reduction of the group runs the
// loop of a [sg] reduction kernel (lanes 16 apart along the row, then a sub-group reduction), stores its value as that kernel
// did, and is read from a private variable after it; then the lanes store the row of n, 16 apart.
void Renderer::cl_row_kernel(const UOp* n, const std::string& out, const std::string& kname, const std::string& label) {
  const std::vector<Dim> dn = dims(n);
  const size_t R = n->shape.size();
  const int64_t L = dn[R - 1].val, rows = numel(n->shape) / L;
  const int W = mtl_ ? kMetalLanes : 16;
  const std::string lane = mtl_ ? "nfc_lane" : "get_sub_group_local_id()";
  Idx idx(R, "0");
  std::ostringstream head;
  int64_t st = 1;
  for (size_t k = R - 1; k-- > 0;) {
    if (!dn[k].one()) {
      idx[k] = "i" + std::to_string(k);
      head << "  const " << ix_ << " " << idx[k] << " = gid";
      if (st > 1) head << " / " << st;
      if (st * dn[k].val < rows) head << " % " << dn[k].val;
      head << ";\n";
    }
    st *= dn[k].val;
  }
  std::ostringstream saved;
  std::swap(body_, saved);
  const std::vector<const UOp*>& group = rowfuse_.at(n);
  // The row value most passes read (S + mask under a softmax, the loaded dP of its gradient) is loaded once into registers
  // (L / 16 a lane, the loops unrolled so the array stays in registers) when at least two passes read it: every pass read
  // the whole row from memory again (the rows of a sub-group each do not stay in cache).
  const UOp* cx = nullptr;
  const int64_t C = L / W;
  if (L % W == 0 && C <= 128 && !std::getenv("NFCUOP_OPENCL_NO_ROWCACHE")) {
    std::vector<const UOp*> cand;
    std::unordered_map<const UOp*, int> passes;
    auto loads = [&](const UOp* x) {
      std::vector<const UOp*> st{x};
      std::unordered_set<const UOp*> seen;
      while (!st.empty()) {
        const UOp* y = st.back();
        st.pop_back();
        if (!seen.insert(y).second || y->op == Op::Const) continue;
        if (real_.count(y) || y->op == Op::Var) return true;
        st.insert(st.end(), y->src.begin(), y->src.end());
      }
      return false;
    };
    auto squeeze = [](const std::vector<int64_t>& sh) {
      std::vector<int64_t> o;
      for (int64_t d : sh)
        if (d != 1) o.push_back(d);
      return o;
    };
    auto walk = [&](const UOp* root) {
      std::unordered_set<const UOp*> seen;
      std::vector<const UOp*> st{root};
      while (!st.empty()) {
        const UOp* y = st.back();
        st.pop_back();
        if (!seen.insert(y).second || y->dtype != DType::Float32 || y->op == Op::Const) continue;
        if (y->shape != n->shape) {   // a reshape adding or dropping axes of 1 keeps the element (and the row loop's lane)
          if (y->op == Op::Reshape && !real_.count(y) && squeeze(y->shape) == squeeze(n->shape) && squeeze(y->src[0]->shape) == squeeze(n->shape))
            st.push_back(y->src[0]);
          continue;
        }
        if (!passes.count(y)) cand.push_back(y);
        passes[y]++;
        if (is_alu(y->op) && (y == root || !real_.count(y)))
          for (auto it = y->src.rbegin(); it != y->src.rend(); ++it) st.push_back(*it);
      }
    };
    for (const UOp* r : group) walk(r->src[0]);
    walk(n);
    int best = 1;
    for (const UOp* y : cand)
      if (passes[y] > best && y != n && loads(y)) best = passes[y], cx = y;
  }
  const bool cache = cx != nullptr;
  const std::string unroll = mtl_ ? "" : "  __attribute__((opencl_unroll_hint))\n";
  auto row_loop = [&](const std::string& var, const std::string& pad) {
    if (cache)
      return unroll + pad + "for (int c = 0; c < " + std::to_string(C) + "; c++) {\n" + pad + "  const " + ix_ + " " + var + " = (" + ix_ +
             ")" + lane + " + c * " + std::to_string(W) + ";\n";
    return pad + "for (" + ix_ + " " + var + " = (" + ix_ + ")" + lane + "; " + var + " < " + std::to_string(L) + "; " + var +
           " += " + std::to_string(W) + ") {\n";
  };
  if (cache) {
    Idx cidx = idx;
    cidx[R - 1] = "i" + std::to_string(R - 1);
    KGen g = kgen();
    const std::string v = elem(cx, cidx, g);
    body_ << "  float xc[" << C << "];\n" << row_loop(cidx[R - 1], "  ");
    for (const std::string& st2 : g.stmts) body_ << "    " << st2 << "\n";
    body_ << "    xc[c] = " << v << ";\n  }\n";
    local_[cx] = "xc[c]";
  }
  for (size_t j = 0; j < group.size(); j++) {
    const UOp* r = group[j];
    def_[r] = cur_kernel_;
    used_.insert(buf_.at(r));
    const std::vector<Dim> ds = dims(r->src[0]);
    Idx ridx = idx;
    ridx[R - 1] = "0";
    std::vector<size_t> loops;
    const Idx sidx = reduce_index(r, ridx, ds, &loops);
    const size_t ax = loops.at(0);
    const bool sum = r->op == Op::ReduceSum;
    const std::string acc = "acc" + std::to_string(j), rv = "r" + std::to_string(ax);
    KGen g = kgen();
    const std::string v = elem(r->src[0], sidx, g);
    body_ << "  float " << acc << " = " << (sum ? "0.0f" : "NAN") << ";\n";
    if (ds[ax].val != L) throw Error("render_opencl: a row reduction over another length");
    body_ << row_loop(rv, "  ");
    for (const std::string& st2 : g.stmts) body_ << "    " << st2 << "\n";
    body_ << "    const float v = " << v << ";\n";
    body_ << "    " << acc << " = " << (sum ? acc + " + v" : "fmax(" + acc + ", v)") << ";\n  }\n";
    if (sum) body_ << "  " << acc << " = " << (mtl_ ? "simd_sum(" : "sub_group_reduce_add(") << acc << ");\n";
    else
      body_ << "  { const int any = " << (mtl_ ? "simd_any(" : "sub_group_any(") << acc << " == " << acc << "); " << acc << " = " << (mtl_ ? "simd_max(" : "sub_group_reduce_max(") << acc << " == " << acc
            << " ? " << acc << " : -INFINITY); if (!any) " << acc << " = NAN; }\n";
    body_ << "  if (" << lane << " == 0) " << buf_.at(r) << "[" << flat(ridx, dims(r)) << "] = " << acc << ";\n";
    local_[r] = acc;
  }
  idx[R - 1] = "i" + std::to_string(R - 1);
  body_ << row_loop(idx[R - 1], "  ");
  point(n, out, idx, dn, 2);
  body_ << "  }\n";
  for (const UOp* r : group) local_.erase(r);
  if (cache) local_.erase(cx);
  std::swap(body_, saved);
  OpenCLKernel k;
  k.name = kname;
  k.label = label + " [row " + std::to_string(group.size()) + (cache ? " cached" : "") + "]";
  k.grf256 = !mtl_ && cache && C > 32;
  std::string decls;
  const std::string params = cl_params(&k, &decls);
  if (mtl_)
    cl_src_ << "kernel void " << kname << "(" << params << ", uint3 nfc_g [[threadgroup_position_in_grid]], uint nfc_lane [[thread_index_in_simdgroup]]) {  /* " << k.label << " */\n"
            << decls << "  const " << ix_ << " gid = (" << ix_ << ")nfc_g.x;\n" << metal_device(head.str() + saved.str()) << "}\n\n";
  else (k.grf256 ? cl_src256_ : cl_src_) << "__attribute__((intel_reqd_sub_group_size(16)))\n__kernel void " << kname << "(" << params << ") {  /* " << k.label << " */\n"
          << decls << "  const " << ix_ << " gid = (" << ix_ << ")get_group_id(0);\n" << head.str() << saved.str() << "}\n\n";
  k.global[0] = rows * W;
  k.local[0] = W;
  cl_prog_.kernels.push_back(k);
  prog_.kernel_names.push_back(k.label);
  prog_.kernels++;
}

// One loop nest as a __kernel: one work-item per element of n (a reduction loops over its axes inside it), or a DPAS GEMM.
// ---- Metal ----

// The head of a Metal program: the C helpers with float for double (Metal has none), and expm1 and log1p, which it lacks too.
static std::string metal_prelude(const std::vector<const UOp*>& order, int kernels, int matmuls, int temps, int64_t arena, bool half) {
  std::ostringstream src;
  src << "/* generated by nfcuop (render_metal): " << kernels << " kernel(s), " << matmuls << " matmul(s), " << temps << " intermediate buffer(s) ("
      << arena << " arena byte(s)) */\n"
      << "#include <metal_stdlib>\nusing namespace metal;\n#pragma METAL fp contract(off)\n"
      << "#ifndef INT32_MAX\n#define INT32_MAX 2147483647\n#define INT32_MIN (-2147483647 - 1)\n#endif\n"
      << "#ifndef INT64_MAX\n#define INT64_MAX 9223372036854775807L\n#define INT64_MIN (-9223372036854775807L - 1)\n#endif\n";
  std::istringstream h(c_helpers(std::any_of(order.begin(), order.end(), [](const UOp* u) { return u->dtype == DType::Int8; })));
  for (std::string l; std::getline(h, l);) {
    if (l.find("nfc_max_f64") != std::string::npos) continue;
    for (size_t p; (p = l.find("double v")) != std::string::npos;) l.replace(p, 6, "float");
    src << l << "\n";
  }
  src << "static inline float nfc_expm1(float x) {   /* Kahan */\n"
      << "  if (x > 88.0f) return exp(x);\n  const float u = exp(x);\n  if (u == 1.0f) return x;\n"
      << "  const float um1 = u - 1.0f;\n  return um1 == -1.0f ? -1.0f : um1 * x / log(u);\n}\n"
      << "static inline float nfc_log1p(float x) {   /* Goldberg */\n"
      << "  if (x > 1.0e30f) return log(x);\n  const float u = 1.0f + x;\n  return u == 1.0f ? x : log(u) * x / (u - 1.0f);\n}\n";
  if (half)   // a node stored in 16 bits
    src << "static inline ushort nfc_st16(float x) { return as_type<ushort>(half(x)); }\n"
        << "static inline float nfc_ld16(ushort u) { return float(as_type<half>(u)); }\n";
  if (matmuls)
    // a tile of an operand: from its memory when it is whole (a stride of 1 along its columns, or along its rows), else element
    // by element through threadgroup memory, zeros past the edges. T: float, or half for an operand stored in 16 bits.
    src << "template <typename I, typename T> static inline simdgroup_matrix<T, 8, 8> nfc_tile(const device T* p, I rs, I cs, I rows, I cols, threadgroup T* t, uint lane) {\n"
        << "  simdgroup_matrix<T, 8, 8> m;\n"
        << "  if (rows >= 8 && cols >= 8 && cs == 1) { simdgroup_load(m, p, ulong(rs)); return m; }\n"
        << "  if (rows >= 8 && cols >= 8 && rs == 1) { simdgroup_load(m, p, ulong(cs), ulong2(0, 0), true); return m; }\n"
        << "  for (uint e = lane; e < 64; e += " << kMetalLanes << ") { const I r = e / 8, c = e % 8; t[e] = r < rows && c < cols ? p[r * rs + c * cs] : T(0); }\n"
        << "  simdgroup_barrier(mem_flags::mem_threadgroup);\n  simdgroup_load(m, t, 8);\n  simdgroup_barrier(mem_flags::mem_threadgroup);\n  return m;\n}\n"
        << "template <typename I, typename T> static inline void nfc_put(simdgroup_float8x8 m, device T* p, I rs, I cs, I rows, I cols, threadgroup float* t, uint lane) {\n"
        << "  if (rows <= 0 || cols <= 0) return;\n"
        << "  simdgroup_store(m, t, 8);\n  simdgroup_barrier(mem_flags::mem_threadgroup);\n"
        << "  for (uint e = lane; e < 64; e += " << kMetalLanes << ") { const I r = e / 8, c = e % 8; if (r < rows && c < cols) p[r * rs + c * cs] = T(t[e]); }\n"
        << "  simdgroup_barrier(mem_flags::mem_threadgroup);\n}\n"
        << "template <typename I> static inline void nfc_put(simdgroup_float8x8 m, device float* p, I rs, I cs, I rows, I cols, threadgroup float* t, uint lane) {\n"
        << "  if (rows >= 8 && cols >= 8 && cs == 1) simdgroup_store(m, p, ulong(rs));\n"
        << "  else nfc_put<I, float>(m, p, rs, cs, rows, cols, t, lane);\n}\n";
  return src.str();
}

// A block of an operand for the NT threads (ti) of a threadgroup to copy: R x C elements of p, strides sr and sc, into d, with zeros but
// for r < nr and c < nc. An empty nr or nc: every block has all its rows or columns.
struct MetalCopy {
  std::string d, p, T;
  int R, C;
  int64_t sr, sc;
  std::string nr, nc;
};

// The copies, one after the other: four elements at a time along a stride of 1 where the block is whole along it, else element by
// element. One branch for them all: with one each a product of 4096 x 4096 matrices took 49 ms and not 44 (M4).
static void metal_copies(std::ostream& o, int NT, const std::vector<MetalCopy>& cs) {
  auto each = [&](const MetalCopy& c, bool fours) {
    const std::string zero = " : " + c.T + (fours ? "4(0)" : "(0)");
    if (fours && (c.sr == 1 || c.sc == 1)) {
      const bool alongc = c.sc == 1;
      const int F = (alongc ? c.C : c.R) / 4;
      const std::string& n = alongc ? c.nr : c.nc;
      o << "      for (int q = int(ti); q < " << c.R * c.C / 4 << "; q += " << NT << ") {\n        const int u = q / " << F << ", v = q % " << F << " * 4;\n        const " << c.T << "4 e = "
        << (n.empty() ? "" : "u < " + n + " ? ") << c.T << "4(((const device packed_" << c.T << "4*)(" << c.p << " + u * " << (alongc ? c.sr : c.sc) << " + v))[0])" << (n.empty() ? "" : zero) << ";\n        ";
      if (alongc) o << "*(threadgroup " << c.T << "4*)(" << c.d << " + u * " << c.C << " + v) = e;\n      }\n";
      else o << "for (int i = 0; i < 4; i++) " << c.d << "[(v + i) * " << c.C << " + u] = e[i];\n      }\n";
      return;
    }
    const std::string in = (c.nr.empty() ? "" : "r < " + c.nr) + (c.nr.empty() || c.nc.empty() ? "" : " && ") + (c.nc.empty() ? "" : "c < " + c.nc);
    o << "      for (int q = int(ti); q < " << c.R * c.C << "; q += " << NT << ") {\n        const int r = q / " << c.C << ", c = q % " << c.C << ";\n        " << c.d << "[q] = "
      << in << (in.empty() ? "" : " ? ") << c.p << "[r * " << c.sr << " + c * " << c.sc << "]" << (in.empty() ? "" : " : " + c.T + "(0)") << ";\n      }\n";
  };
  std::string whole;
  for (const MetalCopy& c : cs) {
    const bool alongc = c.sc == 1;
    const std::string& n = alongc ? c.nc : c.nr;
    if ((alongc || c.sr == 1) && !n.empty()) whole += (whole.empty() ? "" : " && ") + n + " == " + std::to_string(alongc ? c.C : c.R);
  }
  if (!whole.empty()) o << "    if (" << whole << ") {\n";
  for (const MetalCopy& c : cs) each(c, true);
  if (whole.empty()) return;
  o << "    } else {\n";
  for (const MetalCopy& c : cs) each(c, false);
  o << "    }\n";
}

// A GEMM kernel for n when it is a matmul whose operands' bases are stored; false otherwise (n is then a plain reduction). Three
// kinds, by shape:
// - packed: a threadgroup of up to 2 x 2 SIMD-groups computes a block of up to 64 x 64 of C. Per 8 or 16 steps of K its
//   threads copy the block's part of A and B into threadgroup memory, zeros past the edges, and each SIMD-group multiplies its
//   tiles of 8 x 8 (up to 4 x 4) from there, so an element of A or B leaves the device's memory once per block and not once per SIMD-group.
// - direct: a threadgroup is one SIMD-group and loads its TM x TN tiles from the device's memory: products of at most 8 rows or
//   columns, where a block shares too little.
// - vector: M or N is 1.
// The first two sum in the order of K with fused steps. Operands stored in 16 bits (half_) are multiplied as halves; the sums are
// Float32 in any case.
bool Renderer::mtl_matmul(const UOp* n, const std::string& out, const std::string& kname) {
  MatMul mm;
  if (n->op != Op::ReduceSum || !matmul_of(n, &mm, &real_)) return false;
  for (const UOp* b : {mm.a.base, mm.b.base})
    if (b->op != Op::Var && !real_.count(b)) return false;
  use_copies(&mm);
  const bool hA = half_.count(mm.a.base) > 0, hB = half_.count(mm.b.base) > 0, hC = half_.count(n) > 0;   // in 16 bits
  const std::string pa = cl_base(mm.a.base), pb = cl_base(mm.b.base);
  used_.insert(out);
  OpenCLKernel k;
  k.name = kname;
  k.xmx = true;
  k.flops = 2.0 * static_cast<double>(mm.M) * static_cast<double>(mm.N) * static_cast<double>(mm.K) * static_cast<double>(mm.B);
  k.label = std::string(hA && hB ? "matmul[simd fp16] " : hA || hB ? "matmul[simd fp16/32] " : "matmul[simd] ") + std::to_string(mm.M) + "x" + std::to_string(mm.N) + "x" + std::to_string(mm.K) + (mm.B > 1 ? " (batch " + std::to_string(mm.B) + ")" : "");
  const std::string dual = dual_buf(n);   // a 16-bit copy of C stored beside it
  std::string decls;
  const std::string params = cl_params(&k, &decls);
  std::vector<int64_t> cst(n->shape.size(), 0);
  for (int64_t st = 1, q = static_cast<int64_t>(n->shape.size()); q-- > 0;) {
    cst[static_cast<size_t>(q)] = st;
    st *= n->shape[static_cast<size_t>(q)];
  }
  // 32-bit indices when both operands and the result have fewer than 2^31 elements
  const bool small = std::max({numel(mm.a.base->shape), numel(mm.b.base->shape), numel(n->shape)}) <= INT32_MAX;
  const std::string I = small ? "int" : "long";
  const int64_t sAm = mm.a.st[mm.m], sAk = mm.a.st[mm.k], sBn = mm.b.st[mm.n], sBk = mm.b.st[mm.k], K8 = mm.K / 8 * 8;
  const bool vec = mm.M == 1 || mm.N == 1, packed = !vec && std::min(mm.M, mm.N) > 8 && !std::getenv("NFCUOP_METAL_NO_PACK");
  // thin: a block of at most 32 x 32, still of 2 x 2 SIMD-groups (32 x 2048 x 4096 on the M4: 0.45 ms and not 0.62; larger products lose)
  const bool thin = packed && std::min(mm.M, mm.N) <= 32;
  auto across = [&](int64_t size) { return packed && size > (thin ? 16 : 32) ? 2 : 1; };
  auto tiles = [&](int64_t size) { return static_cast<int>(std::min<int64_t>(thin ? 4 : 4 * across(size), (size + 7) / 8) + across(size) - 1) / across(size); };
  const int WM = across(mm.M), WN = across(mm.N);   // SIMD-groups of a threadgroup
  const int TM = tiles(mm.M), TN = tiles(mm.N);     // tiles of a SIMD-group
  const int64_t vl = std::max(mm.M, mm.N);   // vector: the results, VR of them by a SIMD-group
  // of the matrix W and the vector X: the strides along the result and along K
  const int64_t sWo = mm.M == 1 ? sBn : sAm, sWk = mm.M == 1 ? sBk : sAk, sXk = mm.M == 1 ? sAk : sBk;
  const bool vdot = sWk == 1 && mm.K >= 32;   // W contiguous along K: a dot product per result
  const int VR = vdot ? 8 : 128;
  const int BM = vec ? (mm.M == 1 ? 1 : VR) : 8 * TM * WM, BN = vec ? (mm.N == 1 ? 1 : VR) : 8 * TN * WN;
  std::ostringstream& o = cl_src_;
  o << "kernel void " << kname << "(" << params << ", uint3 g [[threadgroup_position_in_grid]], uint lane [[thread_index_in_simdgroup]]"
    << (packed ? ", uint sg [[simdgroup_index_in_threadgroup]], uint ti [[thread_index_in_threadgroup]]" : "") << ") {  /* " << k.label
    << " */\n" << decls;
  if (packed) o << "  threadgroup float ts[" << 64 * WM * WN << "];\n  threadgroup float* const t = ts + sg * 64;\n";
  else if (!vec) o << "  threadgroup float t[64];\n" << (hA || hB ? "  threadgroup half th[64];\n" : "");
  o << "  const " << I << " m0 = " << I << "(g.y) * " << BM << ", n0 = " << I << "(g.x) * " << BN << ";\n"
    << "  " << I << " oa = " << mm.a.off << ", ob = " << mm.b.off << ", oc = 0;\n";
  if (!mm.batch.empty()) {
    o << "  " << I << " bt = g.z;\n";
    for (auto it = mm.batch.rbegin(); it != mm.batch.rend(); ++it)
      o << "  { const " << I << " q = bt % " << n->shape[*it] << "; bt /= " << n->shape[*it] << "; oa += q * " << mm.a.st[*it] << "; ob += q * " << mm.b.st[*it]
        << "; oc += q * " << cst[*it] << "; }\n";
  }
  auto pointer = [&](const char* name, const std::string& buf, bool half, bool in) {   // a buffer as what it holds
    const std::string T = std::string(in ? "const " : "") + "device " + (half ? "half*" : "float*");
    return "  " + T + " " + name + " = " + (half ? "(" + T + ")" + buf : buf);
  };
  const std::string at_c = " + oc + m0 * " + std::to_string(cst[mm.m]) + " + n0 * " + std::to_string(cst[mm.n]) + ";\n";
  o << pointer("A", pa, hA, true) << " + oa + m0 * " << sAm << ";\n" << pointer("B", pb, hB, true) << " + ob + n0 * " << sBn << ";\n"
    << pointer("C", out, hC, false) << at_c;
  if (!dual.empty()) o << pointer("D", dual, true, false) << at_c;
  auto finish = [&] {
    o << "}\n\n";
    k.local[0] = kMetalLanes * WM * WN;
    k.local[1] = k.local[2] = 1;
    k.global[0] = (mm.N + BN - 1) / BN * k.local[0];
    k.global[1] = (mm.M + BM - 1) / BM;
    k.global[2] = mm.B;
    cl_prog_.kernels.push_back(k);
    cl_prog_.xmx_kernels++;
    return true;
  };
  if (vec) {
    const bool row = mm.M == 1;
    const std::string W = row ? "B" : "A", X = row ? "A" : "B", T = (row ? hB : hA) ? "half" : "float", at = row ? "n0" : "m0";
    const int64_t so = row ? cst[mm.n] : cst[mm.m], K4 = mm.K / 128 * 128;
    auto put = [&](const std::string& ind, const std::string& i, const std::string& v) {
      o << ind << "C[" << i << " * " << so << "] = " << (hC ? "half(" : "(") << v << ");\n";
      if (!dual.empty()) o << ind << "D[" << i << " * " << so << "] = half(" << v << ");\n";
    };
    if (vdot) {   // each lane sums every 32nd group of 4 steps of K, for 8 results at once; then the lanes' sums
      o << "  const int rows = min(" << VR << ", int(" << vl << " - " << at << "));\n  float4 s[" << VR << "];\n  for (int r = 0; r < " << VR << "; r++) s[r] = 0.0f;\n";
      auto x4 = [&](const std::string& at_k) {
        if (sXk == 1) return "float4(((const device packed_" + std::string((row ? hA : hB) ? "half" : "float") + "4*)(" + X + " + " + at_k + "))[0])";
        std::string e = "float4(";
        for (int i = 0; i < 4; i++) e += (i ? ", " : "") + X + "[(" + at_k + " + " + std::to_string(i) + ") * " + std::to_string(sXk) + "]";
        return e + ")";
      };
      if (K4) {
        o << "  for (" << I << " k = lane * 4; k < " << K4 << "; k += 128) {\n    const float4 x = " << x4("k") << ";\n"
          << "    for (int r = 0; r < rows; r++) s[r] = fma(float4(((const device packed_" << T << "4*)(" << W << " + r * " << sWo << " + k))[0]), x, s[r]);\n  }\n";
      }
      if (K4 < mm.K)
        o << "  for (" << I << " k = " << K4 << " + lane; k < " << mm.K << "; k += " << kMetalLanes << ") {\n    const float x = " << X << "[k * " << sXk << "];\n"
          << "    for (int r = 0; r < rows; r++) s[r].x = fma(float(" << W << "[r * " << sWo << " + k]), x, s[r].x);\n  }\n";
      o << "  for (int r = 0; r < rows; r++) {\n    const float v = simd_sum(s[r].x + s[r].y + s[r].z + s[r].w);\n    if (lane == 0) {\n";
      put("      ", "r", "v");
      o << "    }\n  }\n";
    } else {   // each lane sums 4 results in the order of K
      o << "  const int r = int(lane) * 4, rows = int(min(" << I << "(" << VR << "), " << I << "(" << vl << " - " << at << ")));\n  if (r >= rows) return;\n  float4 s = 0.0f;\n";
      if (sWo == 1)
        o << "  if (r + 4 <= rows)\n    for (" << I << " k = 0; k < " << mm.K << "; k++) s = fma(float4(((const device packed_" << T << "4*)(" << W << " + r + k * " << sWk
          << "))[0]), float4(" << X << "[k * " << sXk << "]), s);\n  else\n";
      o << "    for (int i = 0; i < 4 && r + i < rows; i++)\n      for (" << I << " k = 0; k < " << mm.K << "; k++) s[i] = fma(float(" << W << "[(r + i) * " << sWo << " + k * " << sWk
        << "]), float(" << X << "[k * " << sXk << "]), s[i]);\n"
        << "  for (int i = 0; i < 4 && r + i < rows; i++) {\n";
      put("    ", "(r + i)", "s[i]");
      o << "  }\n";
    }
    return finish();
  }
  for (int i = 0; i < TM; i++)
    for (int j = 0; j < TN; j++) o << "  simdgroup_float8x8 c" << i << j << "(0.0f);\n";
  if (packed) {
    const int BK = static_cast<int>(std::min<int64_t>(thin || (hA && hB) ? 16 : 8, (mm.K + 7) / 8 * 8)), NT = kMetalLanes * WM * WN;
    const std::string TA = hA ? "half" : "float", TB = hB ? "half" : "float";
    o << "  threadgroup " << TA << " As[" << BM * BK << "];\n  threadgroup " << TB << " Bs[" << BK * BN << "];\n"
      << "  const int rows = int(min(" << I << "(" << BM << "), " << mm.M << " - m0)), cols = int(min(" << I << "(" << BN << "), " << mm.N << " - n0));\n"
      << "  const int sm = int(sg) / " << WN << " * " << 8 * TM << ", sn = int(sg) % " << WN << " * " << 8 * TN << ";\n"
      << "  for (" << I << " k = 0; k < " << mm.K << "; k += " << BK << ") {\n"
      << "    const int steps = int(min(" << I << "(" << BK << "), " << mm.K << " - k));\n"
      << "    threadgroup_barrier(mem_flags::mem_threadgroup);\n";
    // (the strides are I's: an index is computed in I)
    const std::string L = small ? "" : "L";
    const std::string nm = mm.M % BM ? "rows" : "", nn = mm.N % BN ? "cols" : "", nk = mm.K % BK ? "steps" : "";
    metal_copies(o, NT, {{"As", "(A + k * " + std::to_string(sAk) + L + ")", TA, BM, BK, sAm, sAk, nm, nk}, {"Bs", "(B + k * " + std::to_string(sBk) + L + ")", TB, BK, BN, sBk, sBn, nk, nn}});
    o << "    threadgroup_barrier(mem_flags::mem_threadgroup);\n";
    for (int kk = 0; kk < BK; kk += 8) {
      o << "    {\n";
      for (int i = 0; i < TM; i++) o << "      simdgroup_" << TA << "8x8 a" << i << "; simdgroup_load(a" << i << ", As + (sm + " << 8 * i << ") * " << BK << " + " << kk << ", " << BK << ");\n";
      for (int j = 0; j < TN; j++) o << "      simdgroup_" << TB << "8x8 b" << j << "; simdgroup_load(b" << j << ", Bs + " << kk * BN << " + sn + " << 8 * j << ", " << BN << ");\n";
      for (int i = 0; i < TM; i++)
        for (int j = 0; j < TN; j++) o << "      simdgroup_multiply_accumulate(c" << i << j << ", a" << i << ", b" << j << ", c" << i << j << ");\n";
      o << "    }\n";
    }
    o << "  }\n";
  }
  auto step = [&](const std::string& at, int64_t kn) {
    // whole: an operand's tile inside its matrix, for the loop over whole tiles of K
    for (int i = 0; i < TM; i++)
      o << "    const simdgroup_" << (hA ? "half" : "float") << "8x8 a" << i << " = nfc_tile<" << I << ">(A + " << 8 * i * sAm << " + " << at << " * " << sAk << ", " << sAm << ", " << sAk << ", "
        << mm.M << " - m0 - " << 8 * i << ", " << kn << (hA ? ", th" : ", t") << ", lane);\n";
    for (int j = 0; j < TN; j++)
      o << "    const simdgroup_" << (hB ? "half" : "float") << "8x8 b" << j << " = nfc_tile<" << I << ">(B + " << 8 * j * sBn << " + " << at << " * " << sBk << ", " << sBk << ", " << sBn << ", "
        << kn << ", " << mm.N << " - n0 - " << 8 * j << (hB ? ", th" : ", t") << ", lane);\n";
    for (int i = 0; i < TM; i++)
      for (int j = 0; j < TN; j++) o << "    simdgroup_multiply_accumulate(c" << i << j << ", a" << i << ", b" << j << ", c" << i << j << ");\n";
  };
  if (!packed && K8 > 0) {
    o << "  for (" << I << " k = 0; k < " << K8 << "; k += 8) {\n";
    step("k", 8);
    o << "  }\n";
  }
  if (!packed && mm.K % 8) {
    o << "  {\n";
    step(std::to_string(K8), mm.K % 8);
    o << "  }\n";
  }
  const std::string pm = packed ? "sm + " : "", pn = packed ? "sn + " : "";   // the SIMD-group's place in the block
  for (const char* to : {"C", "D"}) {
    if (*to == 'D' && dual.empty()) continue;
    for (int i = 0; i < TM; i++)
      for (int j = 0; j < TN; j++)
        o << "  nfc_put<" << I << ">(c" << i << j << ", " << to << " + (" << pm << 8 * i << ") * " << cst[mm.m] << " + (" << pn << 8 * j << ") * " << cst[mm.n] << ", " << cst[mm.m] << ", " << cst[mm.n]
          << ", " << mm.M << " - m0 - (" << pm << 8 * i << "), " << mm.N << " - n0 - (" << pn << 8 * j << "), t, lane);\n";
  }
  return finish();
}

// The attention of cl_flash on Metal. A SIMD-group takes 8 rows of Q, whose tiles stay in registers; a threadgroup is up to 4 of
// them, which share a block of 32 keys of K^T and V in threadgroup memory (each element read once per 32 rows). Per block: S as
// 8 x 8 products, x by the graph's expression, the rows' running max, the sums and products so far rescaled by E at (old max, new
// max), p = E at (x, new max), O += p @ V; at the end O / sum. Any strides and sizes (zeros past the edges of the operands, and
// keys past the last one have p = 0). Not the unfused kernels' bits; NFCUOP_METAL_NO_FLASH=1 keeps those.
void Renderer::mtl_flash(const UOp* n, const std::string& out, const std::string& kname) {
  const Flash& f = flash_.at(n);
  const MatMul &m1 = f.m1, &m2 = f.m2;
  const char* const saved_ix = ix_;
  struct RestoreIx { const char*& r; const char* v; ~RestoreIx() { r = v; } } restore_ix{ix_, saved_ix};
  bool small = true;
  for (const UOp* u : {f.S, n, f.q, f.kt, f.v}) small = small && numel(u->shape) <= INT32_MAX;
  ix_ = small ? "int32_t" : "int64_t";
  const std::string I = small ? "int" : "long", LL = small ? "" : "L";
  auto L = [](int64_t v) { return std::to_string(v); };
  used_.insert(out);
  for (const UOp* u : {f.S, f.P, f.mx, f.sm}) def_[u] = cur_kernel_;
  const std::string pq = cl_base(f.q), pk = cl_base(f.kt), pv = cl_base(f.v), dual = dual_buf(n);
  const bool hQ = half_.count(f.q) > 0, hK = half_.count(f.kt) > 0, hV = half_.count(f.v) > 0, hC = half_.count(n) > 0;
  auto T = [](bool half) { return std::string(half ? "half" : "float"); };
  const int64_t M = m1.M, KP = m2.K;
  // 8 SIMD-groups a threadgroup, 4 with halves only: on the M4 (12 heads, 1024 tokens, d 64) Float32 took 3.5, 1.73 and 1.51 ms
  // with 2, 4 and 8, halves 1.93, 1.37 and 1.38 ms
  const int KB = 32, WG = static_cast<int>(std::min<int64_t>(hQ && hK && hV ? 4 : 8, (M + 7) / 8)), NT = kMetalLanes * WG;
  const int TD = static_cast<int>((m1.K + 7) / 8), TN = static_cast<int>((m2.N + 7) / 8), D8 = 8 * TD, N8 = 8 * TN;
  // K^T's and V's blocks in one piece of memory, one after the other, when two would not leave room in the 32 KB of a threadgroup
  const bool share = KB * (D8 * (hK ? 2 : 4) + N8 * (hV ? 2 : 4)) > 20 * 1024;
  std::vector<int64_t> cst(n->shape.size());
  for (int64_t st = 1, k = static_cast<int64_t>(cst.size()); k-- > 0;) { cst[static_cast<size_t>(k)] = st; st *= n->shape[static_cast<size_t>(k)]; }
  std::ostringstream o;
  o << "  const " << I << " m0 = (" << I << "(g.x) * " << WG << " + " << I << "(sg)) * 8;\n"
    << "  " << I << " oa = " << m1.a.off << ", ob = " << m1.b.off << ", ov = " << m2.b.off << ", oc = 0, op = 0;\n";
  if (!m2.batch.empty()) {
    o << "  " << I << " bt = g.y;\n";
    for (size_t q = m2.batch.size(); q-- > 0;) {
      const size_t a1 = m1.batch[q], a2 = m2.batch[q];
      o << "  { const " << I << " q = bt % " << n->shape[a2] << "; bt /= " << n->shape[a2] << "; oa += q * " << m1.a.st[a1] << "; ob += q * " << m1.b.st[a1]
        << "; ov += q * " << m2.b.st[a2] << "; oc += q * " << cst[a2] << "; op += q * " << m2.a.st[a2] << "; }\n";
    }
  }
  auto pointer = [&](const char* name, const std::string& buf, bool half, bool in) {
    const std::string t = std::string(in ? "const " : "") + "device " + T(half) + "*";
    return "  " + t + " " + name + " = " + (half ? "(" + t + ")" : "") + buf;
  };
  o << pointer("Q", pq, hQ, true) << " + oa + m0 * " << m1.a.st[m1.m] << ";\n" << pointer("KT", pk, hK, true) << " + ob;\n" << pointer("V", pv, hV, true) << " + ov;\n"
    << pointer("C", out, hC, false) << " + oc;\n";
  if (!dual.empty()) o << pointer("D", dual, true, false) << " + oc;\n";
  if (share) {
    o << "  threadgroup float Ms[" << KB * std::max(D8 * (hK ? 1 : 2), N8 * (hV ? 1 : 2)) / 2 << "];\n  threadgroup " << T(hK) << "* const Ks = (threadgroup " << T(hK) << "*)Ms;\n"
      << "  threadgroup " << T(hV) << "* const Vs = (threadgroup " << T(hV) << "*)Ms;\n";
  } else {
    o << "  threadgroup " << T(hK) << " Ks[" << KB * D8 << "];\n  threadgroup " << T(hV) << " Vs[" << KB * N8 << "];\n";
  }
  o << "  threadgroup float ss[" << WG * 8 * KB << "];\n  threadgroup float* const s = ss + sg * " << 8 * KB << ";\n";
  if (hQ) o << "  threadgroup half ths[" << 64 * WG << "];\n  threadgroup half* const th = ths + sg * 64;\n";
  // P's row of each of the 8 rows, in P's leading axes (a row past the last one computes the last one's again, and is not stored)
  const size_t RP = f.P->shape.size();
  std::vector<int64_t> pst(RP, 1);
  for (size_t k = RP - 1; k-- > 0;) pst[k] = k + 2 < RP ? pst[k + 1] * f.P->shape[k + 1] : 1;
  std::string row = "const " + I + " pr = (op + min(m0 + i, " + I + "(" + L(M - 1) + ")) * " + L(m2.a.st[m2.m]) + LL + ") / " + L(KP) + ";";
  Idx pidx(RP, "0");
  for (size_t k = 0; k + 1 < RP; k++)
    if (f.P->shape[k] > 1) {
      pidx[k] = "pr_" + L(static_cast<int64_t>(k));
      row += " const " + I + " " + pidx[k] + " = pr" + (pst[k] > 1 ? " / " + L(pst[k]) : "") + " % " + L(f.P->shape[k]) + ";";
    }
  pidx[RP - 1] = "j";
  // E at (a, b): the graph's expression with x = a and max = b, as v
  auto E = [&](const std::string& v, const std::string& a, const std::string& b) {
    local_[f.x] = a;
    local_[f.mx] = b;
    KGen g = kgen();
    const std::string e = elem(f.E, pidx, g);
    local_.erase(f.x);
    local_.erase(f.mx);
    std::string r = "{ ";
    for (const std::string& st : g.stmts) r += st + " ";
    return "float " + v + "; " + r + v + " = " + e + "; }";
  };
  for (int k = 0; k < TD; k++)
    o << "  const simdgroup_" << T(hQ) << "8x8 q" << k << " = nfc_tile<" << I << ">(Q + " << 8 * k * m1.a.st[m1.k] << ", " << m1.a.st[m1.m] << ", " << m1.a.st[m1.k] << ", " << M << " - m0, "
      << m1.K - 8 * k << ", " << (hQ ? "th" : "s") << ", lane);\n";
  for (int k = 0; k < TN; k++) o << "  simdgroup_float8x8 y" << k << "(0.0f);\n";
  o << "  float mx[8], ls[8], al[8];\n  for (int i = 0; i < 8; i++) { mx[i] = -INFINITY; ls[i] = 0.0f; }\n"
    << "  for (" << I << " j0 = 0; j0 < " << KP << "; j0 += " << KB << ") {\n"
    << "    const int keys = int(min(" << I << "(" << KB << "), " << KP << " - j0));\n";
  const std::string barrier = "    threadgroup_barrier(mem_flags::mem_threadgroup);\n", one = "    simdgroup_barrier(mem_flags::mem_threadgroup);\n";
  const std::string keys = KP % KB ? "keys" : "";
  const MetalCopy ck{"Ks", "(KT + j0 * " + L(m1.b.st[m1.n]) + LL + ")", T(hK), D8, KB, m1.b.st[m1.k], m1.b.st[m1.n], m1.K % 8 ? L(m1.K) : "", keys},
      cv{"Vs", "(V + j0 * " + L(m2.b.st[m2.k]) + LL + ")", T(hV), KB, N8, m2.b.st[m2.k], m2.b.st[m2.n], keys, m2.N % 8 ? L(m2.N) : ""};
  o << barrier;
  metal_copies(o, NT, share ? std::vector<MetalCopy>{ck} : std::vector<MetalCopy>{ck, cv});
  o << barrier << "    {\n";
  for (int u = 0; u < KB / 8; u++) o << "      simdgroup_float8x8 s" << u << "(0.0f);\n";
  for (int k = 0; k < TD; k++)
    for (int u = 0; u < KB / 8; u++)
      o << "      { simdgroup_" << T(hK) << "8x8 b; simdgroup_load(b, Ks + " << 8 * k * KB + 8 * u << ", " << KB << "); simdgroup_multiply_accumulate(s" << u << ", q" << k << ", b, s" << u << "); }\n";
  for (int u = 0; u < KB / 8; u++) o << "      simdgroup_store(s" << u << ", s + " << 8 * u << ", " << KB << ");\n";
  o << "    }\n" << one;
  local_[f.S] = "sv";
  KGen g = kgen();
  const std::string x = elem(f.x, pidx, g);
  local_.erase(f.S);
  const bool tail = KP % KB != 0;
  o << "    const " << I << " j = " << (tail ? "min(j0 + " + I + "(lane), " + I + "(" + L(KP - 1) + "))" : "j0 + " + I + "(lane)") << ";\n"
    << "    bool scale = false;\n    for (int i = 0; i < 8; i++) {\n      " << row << "\n      const float sv = s[i * " << KB << " + lane];\n";
  for (const std::string& st : g.stmts) o << "      " << st << "\n";
  o << "      const float xv = " << (tail ? "int(lane) >= keys ? -INFINITY : " : "") << x << ";\n"
    << "      const float mo = mx[i], mn = max(mo, simd_max(xv == xv ? xv : -INFINITY)), mu = mn == -INFINITY ? 0.0f : mn;\n      mx[i] = mn;\n"
    << "      if (mn != mo) { " << E("a", "mo", "mu") << " al[i] = a; ls[i] *= a; scale = true; } else al[i] = 1.0f;\n"
    << "      " << E("p", "xv", "mu") << "\n";
  if (tail) o << "      if (int(lane) >= keys) p = 0.0f;\n";
  o << "      ls[i] += p;\n      s[i * " << KB << " + lane] = p;\n    }\n" << one << "    {\n";
  for (int u = 0; u < KB / 8; u++) o << "      simdgroup_float8x8 p" << u << "; simdgroup_load(p" << u << ", s + " << 8 * u << ", " << KB << ");\n";
  // the products so far, through the scores' memory (8 rows of 32: four tiles at a time)
  o << "      if (scale && j0 > 0) {\n" ;
  for (int k = 0; k < TN; k += KB / 8) {
    const int e = std::min(TN, k + KB / 8);
    o << "    " << one;
    for (int t = k; t < e; t++) o << "        simdgroup_store(y" << t << ", s + " << 8 * (t - k) << ", " << KB << ");\n";
    o << "    " << one << "        for (int i = 0; i < 8; i++) s[i * " << KB << " + lane] *= al[i];\n    " << one;
    for (int t = k; t < e; t++) o << "        simdgroup_load(y" << t << ", s + " << 8 * (t - k) << ", " << KB << ");\n";
  }
  o << "    " << one << "      }\n";
  if (share) {
    o << barrier;
    metal_copies(o, NT, {cv});
    o << barrier;
  }
  for (int u = 0; u < KB / 8; u++)
    for (int k = 0; k < TN; k++)
      o << "      { simdgroup_" << T(hV) << "8x8 b; simdgroup_load(b, Vs + " << 8 * u * N8 + 8 * k << ", " << N8 << "); simdgroup_multiply_accumulate(y" << k << ", p" << u << ", b, y" << k << "); }\n";
  o << "    }\n  }\n  for (int i = 0; i < 8; i++) ls[i] = simd_sum(ls[i]);\n";
  for (int k = 0; k < TN; k += KB / 8) {
    const int e = std::min(TN, k + KB / 8);
    o << "  simdgroup_barrier(mem_flags::mem_threadgroup);\n";
    for (int t = k; t < e; t++) o << "  simdgroup_store(y" << t << ", s + " << 8 * (t - k) << ", " << KB << ");\n";
    const int64_t cols = std::min<int64_t>(m2.N, 8 * e) - 8 * k;
    o << "  simdgroup_barrier(mem_flags::mem_threadgroup);\n  for (int i = 0; i < 8 && m0 + i < " << M << (cols < KB ? " && lane < " + L(cols) : "") << "; i++) {\n"
      << "    const float v = s[i * " << KB << " + lane] / ls[i];\n    const " << I << " at = (m0 + i) * " << cst[m2.m] << " + (" << 8 * k << " + " << I << "(lane)) * " << cst[m2.n]
      << ";\n    C[at] = " << (hC ? "half(v)" : "v") << ";\n" << (dual.empty() ? "" : "    D[at] = half(v);\n") << "  }\n";
  }
  OpenCLKernel k;
  k.name = kname;
  k.xmx = true;
  k.flops = 2.0 * static_cast<double>(M) * static_cast<double>(m1.B) * static_cast<double>(KP) * static_cast<double>(m1.K + m2.N);
  k.label = std::string(hQ && hK && hV ? "flash[simd fp16] " : hQ || hK || hV ? "flash[simd fp16/32] " : "flash[simd] ") + L(M) + "x" + L(m2.N) + " keys " + L(KP) + " d " + L(m1.K) +
            (m1.B > 1 ? " (batch " + L(m1.B) + ")" : "");
  std::string decls;
  const std::string params = cl_params(&k, &decls);
  cl_src_ << "kernel void " << kname << "(" << params << ", uint3 g [[threadgroup_position_in_grid]], uint lane [[thread_index_in_simdgroup]], uint sg [[simdgroup_index_in_threadgroup]], uint ti "
          << "[[thread_index_in_threadgroup]]) {  /* " << k.label << " */\n" << decls << metal_device(o.str()) << "}\n\n";
  k.local[0] = NT;
  k.local[1] = k.local[2] = 1;
  k.global[0] = (M + 8 * WG - 1) / (8 * WG) * NT;
  k.global[1] = m1.B;
  k.global[2] = 1;
  cl_prog_.kernels.push_back(k);
  cl_prog_.xmx_kernels++;
  prog_.kernel_names.push_back(k.label);
  prog_.kernels++;
}

void Renderer::cl_kernel(const UOp* n, const std::string& out) {
  cur_kernel_ = prog_.kernels;
  def_[n] = cur_kernel_;
  used_.clear();
  const std::string kname = "k" + std::to_string(cur_kernel_);
  const std::string label = std::string(name(n->op)) + " " + name(n->dtype) + to_string(n->shape) + (half_.count(n) ? " [h]" : "");
  std::ostringstream ko;
  if (flash_.count(n)) {
    if (mtl_) mtl_flash(n, out, kname);
    else cl_flash(n, out, kname);
    return;
  }
  if (mtl_ && xmx_ && mtl_matmul(n, out, kname)) {
    prog_.kernel_names.push_back(cl_prog_.kernels.back().label);
    prog_.kernels++;
    return;
  }
  if (!mtl_ && xmx_ && n->op == Op::ReduceSum && cl_matmul(n, out, kname, ko)) {
    prog_.kernel_names.push_back(cl_prog_.kernels.back().label);
    (cl_prog_.kernels.back().grf256 ? cl_src256_ : cl_src_) << ko.str();
    prog_.kernels++;
    return;
  }
  used_.clear();
  used_.insert(out);
  // 32-bit indices when this kernel's node, the nodes it inlines and the buffers it reads all fit (a program with a
  // matmul has its [M, K, N] product, which does not, but the elementwise kernels around it do): the index math divides by
  // the sizes, and 64-bit division is emulated on the GPU (on the B60 the [2, 6, 2048, 2048] elementwise kernels of
  // attention ran at 180-250 GB/s with 64-bit indices)
  const char* const saved_ix = ix_;
  struct RestoreIx { const char*& r; const char* v; ~RestoreIx() { r = v; } } restore_ix{ix_, saved_ix};
  if (!dyn_) {
    bool small = numel(n->shape) <= INT32_MAX;
    std::unordered_set<const UOp*> seen;
    std::vector<const UOp*> stack(n->src.begin(), n->src.end());
    while (small && !stack.empty()) {
      const UOp* x = stack.back();
      stack.pop_back();
      if (!seen.insert(x).second) continue;
      small = numel(x->shape) <= INT32_MAX;
      if ((!real_.count(x) || fused_.count(x)) && x->op != Op::Var && x->op != Op::Const) stack.insert(stack.end(), x->src.begin(), x->src.end());
    }
    ix_ = small ? "int32_t" : "int64_t";
  }
  if (rowfuse_.count(n)) {
    cl_row_kernel(n, out, kname, label);
    return;
  }
  const std::vector<Dim> dn = dims(n);
  const size_t R = n->shape.size();
  Idx idx(R, "0");
  std::ostringstream head;
  // A transpose (a Permute of Float32 that moves the source's contiguous axis away from the last): work-items one per
  // element write a row and read a column, a different line per lane (a third of the bandwidth on the B60). Instead a
  // work-item computes 16 consecutive elements of the last axis (a) and stores them as one vector, and adjacent lanes take
  // adjacent elements of the output axis (b) that is the source's contiguous one, so each of the 16 loads of a sub-group
  // reads one line.
  int64_t tiled = -1, padded = numel(n->shape);
  if (!mtl_ && n->op == Op::Permute && n->dtype == DType::Float32 && R >= 2 && n->arg[R - 1] != static_cast<int64_t>(R - 1) &&
      std::all_of(dn.begin(), dn.end(), [](const Dim& d) { return d.lit; }) && dn[R - 1].val >= 16)
    for (size_t k = 0; k + 1 < R; k++)
      if (n->arg[k] == static_cast<int64_t>(R - 1) && dn[k].val >= 16) tiled = static_cast<int64_t>(k);
  std::ostringstream tbody;
  if (tiled >= 0) {
    const size_t a = R - 1, b = static_cast<size_t>(tiled);
    const int64_t Na = dn[a].val, Nb = dn[b].val, ta = (Na + 15) / 16, tb = (Nb + 15) / 16;
    padded = numel(n->shape) / Na / Nb * ta * tb * 16;
    head << "  " << ix_ << " t = gid / 16;\n";
    // the axis of fewer tiles innermost: on the B60 the [1536, 8960] and [8960, 1536] transposes of a layer's weights ran
    // in 0.38 and 0.42 ms that way, 0.53 and 0.60 ms the other
    const std::string sb = std::string("const ") + ix_ + " i" + std::to_string(b) + " = t % " + std::to_string(tb) + " * 16 + gid % 16; t /= " + std::to_string(tb) + ";";
    const std::string sa = std::string("const ") + ix_ + " a0 = t % " + std::to_string(ta) + " * 16; t /= " + std::to_string(ta) + ";";
    head << "  " << (ta < tb ? sa : sb) << "\n  " << (ta < tb ? sb : sa) << "\n";
    idx[b] = "i" + std::to_string(b);
    for (size_t k = R; k-- > 0;) {
      if (k == a || k == b || dn[k].one()) continue;
      idx[k] = "i" + std::to_string(k);
      head << "  const " << ix_ << " " << idx[k] << " = t % " << dn[k].val << "; t /= " << dn[k].val << ";\n";
    }
    head << "  if (i" << b << " >= " << Nb << ") return;\n";
    Idx at = idx;
    at[a] = "a0";
    tbody << "  float v[16];\n";
    for (int j = 0; j < 16; j++) {
      Idx ij = idx;
      ij[a] = Na % 16 ? "min(a0 + " + std::to_string(j) + ", (" + ix_ + ")" + std::to_string(Na - 1) + ")" : "(a0 + " + std::to_string(j) + ")";
      KGen g = kgen();
      const std::string v = elem_op(n, ij, g);
      tbody << "  {\n";
      for (const std::string& st2 : g.stmts) tbody << "    " << st2 << "\n";
      tbody << "    v[" << j << "] = " << v << ";\n  }\n";
    }
    const bool h = half_.count(n) > 0;
    const std::string base = h ? "((__global ushort*)" + out + " + " + flat(at, dn) + ")" : out + " + " + flat(at, dn);
    if (Na % 16)
      tbody << "  if (a0 + 16 > " << Na << ") { for (int j = 0; a0 + j < " << Na << "; j++) (" << base << ")[j] = " << (h ? "nfc_st16(v[j])" : "v[j]")
            << "; return; }\n";
    if (h) {
      tbody << "  vstore16((ushort16)(";
      for (int j = 0; j < 16; j++) tbody << (j ? ", " : "") << "nfc_st16(v[" << j << "])";
      tbody << "), 0, " << base << ");\n";
    } else {
      tbody << "  vstore16(vload16(0, v), 0, " << base << ");\n";
    }
  }
  int64_t st = 1;
  for (size_t k = R; tiled < 0 && k-- > 0;) {
    if (!dn[k].one()) {
      idx[k] = "i" + std::to_string(k);
      head << "  const " << ix_ << " " << idx[k] << " = gid";
      if (st > 1) head << " / " << st;
      if (st * dn[k].val < numel(n->shape)) head << " % " << dn[k].val;
      head << ";\n";
    }
    st *= dn[k].val;
  }
  std::ostringstream saved;
  std::swap(body_, saved);
  // A Float32 reduction along one long axis: a sub-group of 16 per output, the lanes 16 apart along the axis (adjacent lanes
  // read adjacent addresses when the axis is the contiguous one), then a sub-group reduction. One work-item walking the whole
  // axis reads 16 rows at once per sub-group and ran at a tenth of the bandwidth. The sum's order differs from the
  // interpreter's (16 partial sums), so short axes keep the serial loop.
  bool sg = false, col = false;
  int64_t col_groups = 0;
  // A reduction across rows (the axis is not the last, and the last is at least 16 long: a bias's gradient, [2048, 1536] to
  // [1536]) with a sub-group per output puts its lanes in 16 rows, 16 lines per load (135 GB/s on the B60). Instead
  // (`[col]`) the lanes take 16 adjacent outputs along the last axis, 16 sub-groups of a work-group each take every 16th
  // row, and sub-group 0 adds their 16 partial results in order from local memory.
  if (!mtl_ && n->dtype == DType::Float32 && is_reduce(n->op) && !dyn_) {
    const std::vector<Dim> ds = dims(n->src[0]);
    std::vector<size_t> loops;
    Idx probe = idx;
    reduce_index(n, probe, ds, &loops);
    const size_t Rn = n->shape.size();
    if (loops.size() == 1 && loops[0] + 1 != Rn && ds[loops[0]].lit && ds[loops[0]].val >= 64 && dn[Rn - 1].lit && dn[Rn - 1].val >= 16) {
      col = true;
      const size_t ax = loops[0];
      const int64_t N = dn[Rn - 1].val, T = (N + 15) / 16;
      head.str("");
      head << "  const int lane = get_sub_group_local_id(), sgi = get_sub_group_id();\n";
      head << "  " << ix_ << " t = gid / " << T << ";\n";
      head << "  const " << ix_ << " colo = gid % " << T << " * 16 + lane;\n";
      head << "  const " << ix_ << " i" << Rn - 1 << " = min(colo, (" << ix_ << ")" << N - 1 << ");\n";
      Idx cidx(Rn, "0");
      cidx[Rn - 1] = "i" + std::to_string(Rn - 1);
      int64_t others = 1;
      for (size_t k = Rn - 1; k-- > 0;) {
        if (dn[k].one()) continue;
        cidx[k] = "i" + std::to_string(k);
        head << "  const " << ix_ << " " << cidx[k] << " = t % " << dn[k].val << "; t /= " << dn[k].val << ";\n";
        others *= dn[k].val;
      }
      col_groups = others * T;
      std::vector<size_t> l2;
      const Idx sidx = reduce_index(n, cidx, ds, &l2);
      const bool sum = n->op == Op::ReduceSum;
      KGen g = kgen();
      const std::string v = elem(n->src[0], sidx, g);
      const std::string rv = "r" + std::to_string(ax);
      body_ << "  float acc = " << (sum ? "0.0f" : "NAN") << ";\n";
      body_ << "  for (" << ix_ << " " << rv << " = sgi; " << rv << " < " << ds[ax].val << "; " << rv << " += 16) {\n";
      for (const std::string& st2 : g.stmts) body_ << "    " << st2 << "\n";
      body_ << "    const float v = " << v << ";\n";
      body_ << "    acc = " << (sum ? "acc + v" : "fmax(acc, v)") << ";\n  }\n";
      body_ << "  __local float part[256];\n  part[sgi * 16 + lane] = acc;\n  barrier(CLK_LOCAL_MEM_FENCE);\n";
      body_ << "  if (sgi != 0 || colo >= " << N << ") return;\n";
      body_ << "  for (int s = 1; s < 16; s++) acc = " << (sum ? "acc + part[s * 16 + lane]" : "fmax(acc, part[s * 16 + lane])") << ";\n";
      const std::string at = flat(cidx, dn);
      if (half_.count(n)) body_ << "  ((__global ushort*)" << out << ")[" << at << "] = nfc_st16(acc);\n";
      else body_ << "  " << out << "[" << at << "] = acc;\n";
      const std::string d = dual_buf(n);
      if (!d.empty()) body_ << "  ((__global ushort*)" << d << ")[" << at << "] = nfc_st16(acc);\n";
    }
  }
  if (!col && n->dtype == DType::Float32 && is_reduce(n->op)) {
    const std::vector<Dim> ds = dims(n->src[0]);
    std::vector<size_t> loops;
    const Idx sidx = reduce_index(n, idx, ds, &loops);
    if (loops.size() == 1 && ds[loops[0]].lit && ds[loops[0]].val >= 64) {
      sg = true;
      const size_t ax = loops[0];
      const bool sum = n->op == Op::ReduceSum;
      KGen g = kgen();
      const std::string v = elem(n->src[0], sidx, g);
      body_ << "  float acc = " << (sum ? "0.0f" : "NAN") << ";\n";   // the max skips NaN (nfc_max_f32): NaN only when all are
      body_ << "  for (" << ix_ << " r" << ax << " = (" << ix_ << ")" << (mtl_ ? "nfc_lane" : "get_sub_group_local_id()") << "; r" << ax << " < " << ds[ax].val << "; r" << ax
            << " += " << (mtl_ ? kMetalLanes : 16) << ") {\n";
      for (const std::string& st2 : g.stmts) body_ << "    " << st2 << "\n";
      body_ << "    const float v = " << v << ";\n";
      body_ << "    acc = " << (sum ? "acc + v" : "fmax(acc, v)") << ";\n  }\n";
      if (mtl_ && sum) body_ << "  acc = simd_sum(acc);\n";
      else if (mtl_) body_ << "  { const bool any = simd_any(acc == acc); acc = simd_max(acc == acc ? acc : -INFINITY); if (!any) acc = NAN; }\n";
      else if (sum) body_ << "  acc = sub_group_reduce_add(acc);\n";
      else body_ << "  { const int any = sub_group_any(acc == acc); acc = sub_group_reduce_max(acc == acc ? acc : -INFINITY); if (!any) acc = NAN; }\n";
      if (half_.count(n)) body_ << (mtl_ ? "  if (nfc_lane == 0) " : "  if (get_sub_group_local_id() == 0) ") << "((__global ushort*)" << out << ")[" << flat(idx, dn) << "] = nfc_st16(acc);\n";
      else body_ << (mtl_ ? "  if (nfc_lane == 0) " : "  if (get_sub_group_local_id() == 0) ") << out << "[" << flat(idx, dn) << "] = acc;\n";
      const std::string d = dual_buf(n);
      if (!d.empty()) body_ << (mtl_ ? "  if (nfc_lane == 0) " : "  if (get_sub_group_local_id() == 0) ") << "((__global ushort*)" << d << ")[" << flat(idx, dn) << "] = nfc_st16(acc);\n";
    }
  }
  if (tiled >= 0) body_ << tbody.str();
  else if (!sg && !col) point(n, out, idx, dn, 1);
  std::swap(body_, saved);   // saved now holds the kernel's body
  OpenCLKernel k;
  k.name = kname;
  k.label = label + (sg ? " [sg]" : "") + (col ? " [col]" : "") + (tiled >= 0 ? " [t16]" : "");
  std::string decls;
  const std::string params = cl_params(&k, &decls);
  if (mtl_) {
    k.global[0] = std::max<int64_t>(1, numel(n->shape)) * (sg ? kMetalLanes : 1);
    if (sg) k.local[0] = kMetalLanes;
    if (k.global[0] > UINT32_MAX) throw Error("render_metal: " + label + " has more elements than a dispatch has threads (2^32 - 1)");
    cl_src_ << "kernel void " << kname << "(" << params << (params.empty() ? "" : ", ")
            << (sg ? "uint3 nfc_g [[threadgroup_position_in_grid]], uint nfc_lane [[thread_index_in_simdgroup]]"
                   : "uint3 nfc_g [[thread_position_in_grid]]")
            << ") {  /* " << k.label << " */\n" << decls << "  const " << ix_ << " gid = (" << ix_ << ")nfc_g.x;\n" << metal_device(head.str() + saved.str()) << "}\n\n";
    cl_prog_.kernels.push_back(k);
    prog_.kernel_names.push_back(label);
    prog_.kernels++;
    return;
  }
  cl_src_ << (sg || col ? "__attribute__((intel_reqd_sub_group_size(16)))\n" : "") << "__kernel void " << kname << "(" << params << ") {  /* "
          << k.label << " */\n" << decls << "  const " << ix_ << " gid = (" << ix_ << ")" << (sg || col ? "get_group_id(0)" : "get_global_id(0)") << ";\n"
          << head.str() << saved.str() << "}\n\n";
  k.global[0] = col ? col_groups * 256 : std::max<int64_t>(1, padded) * (sg ? 16 : 1);
  if (sg) k.local[0] = 16;
  if (col) k.local[0] = 256;
  cl_prog_.kernels.push_back(k);
  prog_.kernel_names.push_back(label);
  prog_.kernels++;
}

void Renderer::cl_finish(const std::vector<const UOp*>& temps, const ArenaPlan& plan, const std::vector<std::pair<const UOp*, int>>& dup,
                         const std::unordered_map<const UOp*, int>& out_slot) {
  std::ostringstream src;
  if (mtl_) src << metal_prelude(order_, prog_.kernels, cl_prog_.xmx_kernels, static_cast<int>(temps.size()), prog_.arena_bytes, !half_.empty());
  else src << "/* generated by nfcuop (render_opencl): " << prog_.kernels << " kernel(s), " << cl_prog_.xmx_kernels << " on XMX, " << temps.size()
      << " intermediate buffer(s) (" << prog_.arena_bytes << " arena byte(s)) */\n"
      << "#pragma OPENCL FP_CONTRACT OFF\n"
      << "#pragma OPENCL EXTENSION cl_khr_fp64 : enable\n"
      << "typedef uchar uint8_t;\ntypedef char int8_t;\ntypedef int int32_t;\ntypedef uint uint32_t;\ntypedef long int64_t;\ntypedef ulong uint64_t;\n"
      << "#define INT32_MAX 2147483647\n#define INT32_MIN (-2147483647 - 1)\n"
      << "#define INT64_MAX 9223372036854775807L\n#define INT64_MIN (-9223372036854775807L - 1)\n";
  if (!mtl_) src << c_helpers(std::any_of(order_.begin(), order_.end(), [](const UOp* u) { return u->dtype == DType::Int8; })) << "\n";
  // the 16-bit helpers: for the XMX kernels, and for 16-bit inputs and outputs in a program without one
  const bool any16 = !mtl_ && (cl_prog_.xmx_kernels > 0 || !half_out_.empty());
  if (any16 && mm_prec_ == MatmulPrecision::BF16)   // round to nearest even; NaN stays NaN
    src << "#ifdef cl_intel_bfloat16_conversions\nstatic inline ushort nfc_bf16(float x) { return intel_convert_bfloat16_as_ushort(x); }\n#else\n"
        << "static inline ushort nfc_bf16(float x) { const uint u = as_uint(x); return x != x ? (ushort)0x7fc0 : (ushort)((u + 0x7fffu + ((u >> 16) & 1u)) >> 16); }\n#endif\n\n";
  if (any16 && mm_prec_ == MatmulPrecision::FP16)
    src << "#pragma OPENCL EXTENSION cl_khr_fp16 : enable\nstatic inline ushort nfc_f16(float x) { return as_ushort(convert_half_rte(x)); }\n\n";
  if (any16 && mm_prec_ == MatmulPrecision::FP16)   // a node stored in 16 bits (half_)
    src << "#define nfc_st16 nfc_f16\nstatic inline float nfc_ld16(ushort u) { return convert_float(as_half(u)); }\n\n";
  if (any16 && mm_prec_ == MatmulPrecision::BF16)
    src << "#define nfc_st16 nfc_bf16\nstatic inline float nfc_ld16(ushort u) { return as_float((uint)u << 16); }\n\n";
  for (size_t t = 0; t < temps.size(); t++) src << "#define NFC_OFF" << t << " " << plan.offsets.at(planner_name(t)) << "\n";
  cl_prog_.source = src.str() + "\n" + cl_src_.str();
  if (cl_src256_.tellp() > 0) cl_prog_.source256 = src.str() + "\n" + cl_src256_.str();
  cl_prog_.inputs = inputs_;
  cl_prog_.outputs = prog_.outputs;
  for (const auto& kv : out_slot)   // the outputs stored in 16 bits (half_outputs)
    if (half_.count(kv.first) || half_copy_.count(kv.first))
      cl_prog_.outputs[static_cast<size_t>(kv.second)].half = mm_prec_ == MatmulPrecision::BF16 ? 'b' : 'h';
  cl_prog_.arena_bytes = prog_.arena_bytes;
  cl_prog_.temporaries = static_cast<int>(temps.size());
  for (const auto& d : dup) cl_prog_.copies.push_back({out_slot.at(d.first), d.second});
}

// ---- CUDA ----

// The inputs and outputs in 16 bits (CudaOptions): any kernel converts them as it loads or stores them.
void Renderer::cuda_half(const std::vector<const UOp*>& roots, const std::unordered_set<const UOp*>& is_root) {
  for (const std::string& name : half_in_) {
    auto it = in_index_.find(name);
    if (it == in_index_.end()) throw Error("render_cuda: half input " + name + " is not an input");
    if (inputs_[static_cast<size_t>(it->second)].dtype != DType::Float32) throw Error("render_cuda: half input " + name + " is not Float32");
    inputs_[static_cast<size_t>(it->second)].half = 'h';
  }
  for (const UOp* u : order_)
    if (u->op == Op::Var && half_in_.count(u->name)) {
      if (is_root.count(u)) throw Error("render_cuda: half input " + u->name + " is also an output");
      half_.insert(u);
    }
  for (int i : half_out_) {
    if (i < 0 || i >= static_cast<int>(roots.size())) throw Error("render_cuda: half output " + std::to_string(i) + " is not an output");
    const UOp* r = roots[static_cast<size_t>(i)];
    if (r->dtype != DType::Float32 || r->op == Op::Var || r->op == Op::Const || uses_.at(r) > 1)
      throw Error("render_cuda: half output " + std::to_string(i) + " must be a computed Float32 output that nothing else reads, given once");
    half_.insert(r);
  }
}

// Whether u is computed again where it is read rather than stored: at most 8 operations on at most 2 loads. A load of the stored
// value would cost as much as one of its operands, and storing it a pass over memory.
bool Renderer::light(const UOp* u) const {
  int ops = 0, loads = 0;
  std::unordered_set<const UOp*> seen;
  std::vector<const UOp*> stack{u};
  while (!stack.empty()) {
    const UOp* x = stack.back();
    stack.pop_back();
    if (!seen.insert(x).second || x->op == Op::Const) continue;
    if (real_.count(x) || x->op == Op::Var) {
      if (++loads > 2) return false;
      continue;
    }
    if (!is_movement(x->op) && ++ops > 8) return false;
    stack.insert(stack.end(), x->src.begin(), x->src.end());
  }
  return true;
}

// The kernels in order. Elementwise nodes of one shape that read each other, or a common buffer, at their own element are one
// kernel: the shared values stay in registers, and only what another kernel reads is stored. A node's level is the number of
// kernels that must run before its own; reading a node at another index (through a movement op) or a reduction puts it after
// that node's kernel, so the nodes of one level never wait for each other and a group of them has no cycle.
void Renderer::cuda_group(const std::unordered_set<const UOp*>& is_root) {
  struct Reads { std::unordered_set<const UOp*> same, other; };
  std::unordered_map<const UOp*, Reads> reads;
  std::unordered_map<const UOp*, int> level;
  std::vector<const UOp*> nodes;   // the stored nodes with a kernel
  auto fusible = [&](const UOp* u) { return is_alu(u->op) && !rowfuse_.count(u); };
  for (const UOp* n : order_) {
    if (!real_.count(n)) continue;
    Reads& r = reads[n];
    std::set<std::pair<const UOp*, bool>> seen;
    std::vector<std::pair<const UOp*, bool>> stack;   // (node, read at n's own index)
    for (const UOp* s : n->src) stack.push_back({s, is_alu(n->op) && s->shape == n->shape});
    if (n->op == Op::Var) r.other.insert(n);          // an input given as an output: a copy
    while (!stack.empty()) {
      const auto [x, same] = stack.back();
      stack.pop_back();
      if (!seen.insert({x, same}).second) continue;
      if (real_.count(x) || x->op == Op::Var || x->op == Op::Const) {
        if (x->op != Op::Const) (same ? r.same : r.other).insert(x);
        continue;
      }
      for (const UOp* s : x->src) stack.push_back({s, same && is_alu(x->op) && s->shape == x->shape});
    }
    int l = 1;
    auto of = [&](const UOp* x) { auto it = level.find(x); return it == level.end() || x == n ? 0 : it->second; };   // an input: 0
    for (const UOp* x : r.other) l = std::max(l, of(x) + 1);
    for (const UOp* x : r.same) l = std::max(l, of(x) + (fusible(n) && fusible(x) ? 0 : 1));
    level[n] = l;
    nodes.push_back(n);
  }
  std::unordered_map<const UOp*, const UOp*> up;
  std::function<const UOp*(const UOp*)> find = [&](const UOp* x) {
    auto it = up.find(x);
    if (it == up.end() || it->second == x) return x;
    return it->second = find(it->second);
  };
  std::map<std::tuple<int, Shape, const UOp*>, const UOp*> reader;   // (level, shape, buffer) -> a node that reads it at its element
  for (const UOp* n : nodes) {
    if (!fusible(n)) continue;
    for (const UOp* x : reads[n].same)
      if (level.count(x) && level[x] == level[n] && x != n) up[find(n)] = find(x);
    for (const auto* set : {&reads[n].same, &reads[n].other})
      for (const UOp* x : *set) {
        auto ins = reader.insert({{level[n], n->shape, x}, n});
        if (!ins.second && find(n) != find(ins.first->second)) up[find(n)] = find(ins.first->second);
      }
  }
  std::map<int, std::vector<const UOp*>> firsts;
  std::unordered_map<const UOp*, std::vector<const UOp*>> members;
  for (const UOp* n : nodes) {
    if (fused_.count(n)) {   // a row kernel's reduction
      unstored_.insert(n);
      continue;
    }
    std::vector<const UOp*>& m = members[find(n)];
    if (m.empty()) firsts[level[n]].push_back(find(n));
    m.push_back(n);
  }
  for (const auto& kv : firsts) for (const UOp* f : kv.second) cuda_groups_.push_back(members[f]);
  std::unordered_set<const UOp*> outside;   // read by another kernel
  for (const UOp* n : nodes) {
    for (const UOp* x : reads[n].other) outside.insert(x);
    for (const UOp* x : reads[n].same) if (find(x) != find(n)) outside.insert(x);
  }
  for (const auto& g : cuda_groups_)
    for (const UOp* n : g) if (!is_root.count(n) && !outside.count(n)) unstored_.insert(n);   // stored through an output, or a value
  cuda_stages();
}

// An output that is a Reshape or Permute of a node nothing else moves: the node's kernel stores its elements at their places in
// the output, and the output has no kernel of its own.
void Renderer::cuda_through(const std::vector<const UOp*>& roots) {
  const std::unordered_set<const UOp*> is_root(roots.begin(), roots.end());
  for (const UOp* r : is_root) {
    const UOp* x = r;
    while ((x->op == Op::Reshape || x->op == Op::Permute) && (x == r || (!is_root.count(x) && uses_.at(x) == 1))) x = x->src[0];
    if (x == r || x->op == Op::Var || x->op == Op::Const || is_root.count(x) || through_.count(x) || uses_.at(r) > std::count(roots.begin(), roots.end(), r)) continue;
    for (const UOp* y = r; y != x; y = y->src[0]) real_.erase(y);
    real_.insert(x);
    through_[x] = r;
  }
}

// The flat index in the output through_[x] of the element of x at idx.
std::string Renderer::through_index(const UOp* x, const Idx& idx, KGen& g) const {
  std::vector<const UOp*> path;
  for (const UOp* y = through_.at(x); y != x; y = y->src[0]) path.push_back(y);
  Idx at = idx;
  for (size_t k = path.size(); k-- > 0;) {
    const UOp* y = path[k];
    if (y->op == Op::Reshape) {
      at = regroup(y->src[0]->shape, at, y->shape, g);
    } else {
      Idx to(at.size());
      for (size_t d = 0; d < at.size(); d++) to[d] = at[static_cast<size_t>(y->arg[d])];
      at = to;
    }
  }
  return flat(at, dims(through_.at(x)));
}

namespace {
constexpr int64_t kStageRows = 32, kStageCols = 32, kRun = 8;   // a block computes 32 x 32 elements of a stage, a thread 8 rows
}

// Finds the stages: of the kernels that read a group's stored nodes there is one, of the same shape, and it reads them at
// constant offsets of at most 4 in the last two axes and none in the others.
void Renderer::cuda_stages() {
  std::unordered_map<const UOp*, size_t> group_of;
  for (size_t i = 0; i < cuda_groups_.size(); i++) for (const UOp* n : cuda_groups_[i]) group_of[n] = i;
  auto plain = [&](const std::vector<const UOp*>& g) { return is_alu(g[0]->op) && !rowfuse_.count(g[0]); };
  struct Read { bool constant = true; int64_t lo[2] = {0, 0}, hi[2] = {0, 0}; };
  std::vector<std::map<size_t, Read>> reads(cuda_groups_.size());   // a kernel -> how it reads the others
  std::vector<std::set<size_t>> readers(cuda_groups_.size());
  for (size_t i = 0; i < cuda_groups_.size(); i++) {
    const std::vector<const UOp*>& grp = cuda_groups_[i];
    std::vector<const UOp*> tops = grp;
    if (rowfuse_.count(grp[0])) for (const UOp* r : rowfuse_.at(grp[0])) tops.push_back(r);
    for (const UOp* n : tops) {
      const bool red = is_reduce(n->op);
      const UOp* x = red ? n->src[0] : n;
      const size_t r = x->shape.size();
      Idx idx(r);
      for (size_t k = 0; k < r; k++) idx[k] = "i" + std::to_string(k);
      const bool ok = plain(grp) && r >= 2;
      probe_ = [&](const UOp* m, const Idx& at, KGen& g) {
        auto it = group_of.find(m);
        if (it == group_of.end() || it->second == i) return;
        Read& rd = reads[i][it->second];
        readers[it->second].insert(i);
        rd.constant = rd.constant && ok && m->shape == x->shape;
        for (size_t k = 0; rd.constant && k < r; k++) {
          const auto [base, c] = g.split(at[k]);
          rd.constant = base == idx[k] && (c == 0 || k + 2 >= r) && c >= -4 && c <= 4;
          if (k + 2 >= r) {
            rd.lo[k + 2 - r] = std::max(rd.lo[k + 2 - r], -c);
            rd.hi[k + 2 - r] = std::max(rd.hi[k + 2 - r], c);
          }
        }
      };
      KGen g = kgen();
      if (red) elem(x, idx, g);
      else elem_op(n, idx, g);
      probe_ = nullptr;
    }
  }
  std::vector<bool> gone(cuda_groups_.size(), false), has(cuda_groups_.size(), false);
  for (size_t i = 0; i < cuda_groups_.size(); i++) {
    const std::vector<const UOp*>& g = cuda_groups_[i];
    if (!plain(g) || readers[i].size() != 1) continue;
    const size_t to = *readers[i].begin();
    const Read& rd = reads[to].at(i);
    const Shape& sh = g[0]->shape;
    if (!rd.constant || !plain(cuda_groups_[to]) || has[to] || has[i] || sh.size() < 2 || sh[sh.size() - 2] < kRun || sh.back() < kRun) continue;
    if (std::any_of(g.begin(), g.end(), [&](const UOp* n) { return through_.count(n) || (!unstored_.count(n) && uses_.at(n) == 0) || half_.count(n); })) continue;
    bool root = false;   // an output has to be stored for its own sake
    for (const UOp* n : g) root = root || root_.count(n);
    if (root) continue;
    Stage st;
    st.nodes = g;
    for (int k = 0; k < 2; k++) { st.lo[k] = rd.lo[k]; st.hi[k] = rd.hi[k]; }
    stage_of_[cuda_groups_[to][0]] = st;
    has[to] = gone[i] = true;
    for (const UOp* n : g) if (!unstored_.count(n)) { unstored_.insert(n); staged_.insert(n); }
  }
  std::vector<std::vector<const UOp*>> left;
  for (size_t i = 0; i < cuda_groups_.size(); i++) if (!gone[i]) left.push_back(cuda_groups_[i]);
  cuda_groups_ = std::move(left);
}

// One kernel. A thread per element, 256 a block, walks a reduction's axes in the interpreter's order. A Float32 reduction along
// the contiguous axis, at least 64 long, has a warp per output instead, its lanes on adjacent elements ([warp]), and so has a
// softmax's row with its reductions ([row k]).
void Renderer::cuda_kernel(const std::vector<const UOp*>& group) {
  constexpr int64_t kBlock = 256, kWarp = 32;
  const UOp* n = group[0];
  cur_kernel_ = prog_.kernels;
  for (const UOp* m : group) def_[m] = cur_kernel_;
  used_.clear();
  bool small = true;   // 32-bit indices when all it touches fits (and the last block's thread numbers)
  {
    std::unordered_set<const UOp*> seen;
    std::vector<const UOp*> stack(group.begin(), group.end());
    while (small && !stack.empty()) {
      const UOp* x = stack.back();
      stack.pop_back();
      if (!seen.insert(x).second) continue;
      small = numel(x->shape) <= INT32_MAX - kBlock;
      if (std::count(group.begin(), group.end(), x) || !real_.count(x) || fused_.count(x) || unstored_.count(x)) stack.insert(stack.end(), x->src.begin(), x->src.end());
    }
  }
  struct RestoreIx { const char*& r; const char* v; ~RestoreIx() { r = v; } } restore{ix_, ix_};
  ix_ = small ? "int32_t" : "int64_t";
  const std::string ix = ix_;
  const std::vector<Dim> dn = dims(n);
  const size_t R = n->shape.size();
  const bool row = rowfuse_.count(n) > 0;
  bool warp = row;
  if (is_reduce(n->op) && n->dtype == DType::Float32 && n->arg.size() == 1) {
    const Shape& ss = n->src[0]->shape;
    size_t last = ss.size();
    while (last > 0 && ss[last - 1] == 1) last--;
    warp = last > 0 && n->arg[0] == static_cast<int64_t>(last - 1) && ss[last - 1] >= 64;
  }
  const bool plain = !row && !is_reduce(n->op);
  if (plain) {
    cuda_elementwise(group);
    return;
  }
  const int64_t count = numel(n->shape) / (row ? n->shape.back() : 1);   // the kernel's outputs: elements, or rows
  std::ostringstream b;
  b << "  const " << ix << " gid = (" << ix << ")blockIdx.x * " << (warp ? kBlock / kWarp : kBlock) << " + threadIdx.x" << (warp ? " / 32" : "") << ";\n"
    << "  if (gid >= " << count << ") return;\n";
  if (warp) b << "  const int lane = threadIdx.x % 32;\n";
  Idx idx(R, "0");
  int64_t st = 1;
  for (size_t k = row ? R - 1 : R; k-- > 0;) {
    if (dn[k].one()) continue;
    idx[k] = "i" + std::to_string(k);
    b << "  const " << ix << " " << idx[k] << " = gid";
    if (st > 1) b << " / " << st;
    if (st * dn[k].val < count) b << " % " << dn[k].val;
    b << ";\n";
    st *= dn[k].val;
  }
  auto warp_reduce = [&](const UOp* r, const Idx& at, const std::string& acc) {   // r at `at`, in every lane of the warp
    const std::vector<Dim> ds = dims(r->src[0]);
    std::vector<size_t> loops;
    const Idx sidx = reduce_index(r, at, ds, &loops);
    const std::string rv = "r" + std::to_string(loops.at(0));
    const bool sum = r->op == Op::ReduceSum;
    KGen g = kgen();
    const std::string v = elem(r->src[0], sidx, g);
    b << "  float " << acc << " = " << (sum ? "0.0f" : "NAN") << ";\n";
    b << "  for (" << ix << " " << rv << " = lane; " << rv << " < " << ds[loops[0]].val << "; " << rv << " += 32) {\n";
    for (const std::string& s : g.stmts) b << "    " << s << "\n";
    b << "    " << acc << " = " << (sum ? acc + " + " + v : "nfc_max_f32(" + acc + ", " + v + ")") << ";\n  }\n";
    b << "  " << acc << " = nfc_warp_" << (sum ? "sum" : "max") << "(" << acc << ");\n";
  };
  std::string label = std::string(name(n->op)) + " " + name(n->dtype) + to_string(n->shape);
  if (row) {
    const std::vector<const UOp*>& reds = rowfuse_.at(n);
    for (size_t j = 0; j < reds.size(); j++) {
      const std::string acc = "acc" + std::to_string(j);
      warp_reduce(reds[j], idx, acc);
      local_[reds[j]] = acc;
    }
    idx[R - 1] = "i" + std::to_string(R - 1);
    b << "  for (" << ix << " " << idx[R - 1] << " = lane; " << idx[R - 1] << " < " << dn[R - 1].val << "; " << idx[R - 1] << " += 32) {\n";
    KGen g = kgen();
    const std::string v = g.bind("float", elem_op(n, idx, g));
    const std::string store = cuda_store(n, idx, v, g);
    for (const std::string& s : g.stmts) b << "    " << s << "\n";
    b << store << "  }\n";
    for (const UOp* r : reds) local_.erase(r);
    label += " [row " + std::to_string(reds.size()) + "]";
  } else if (warp) {
    warp_reduce(n, idx, "acc");
    KGen g = kgen();
    const std::string store = cuda_store(n, idx, "acc", g, "lane == 0");
    for (const std::string& s : g.stmts) b << "  " << s << "\n";
    b << store;
    label += " [warp]";
  } else {   // the reduction in one thread
    const std::vector<Dim> ds = dims(n->src[0]);
    std::vector<size_t> loops;
    const Idx sidx = reduce_index(n, idx, ds, &loops);
    const std::string T = ctype(n->dtype);
    KGen g = kgen();
    const std::string v = elem(n->src[0], sidx, g);
    b << "  " << T << " acc = 0;\n  int first = 1;\n";
    for (size_t ax : loops) b << "  for (" << ix << " r" << ax << " = 0; r" << ax << " < " << ds[ax].expr << "; r" << ax << "++) {\n";
    for (const std::string& s : g.stmts) b << "    " << s << "\n";
    b << "    const " << T << " v = " << v << ";\n    acc = first ? v : " << alu2(n->op == Op::ReduceSum ? Op::Add : Op::Max, n->dtype, "acc", "v")
      << ";\n    first = 0;\n";
    for (size_t k = 0; k < loops.size(); k++) b << "  }\n";
    KGen gs = kgen();
    const std::string st2 = cuda_store(n, idx, "acc", gs);
    for (const std::string& s : gs.stmts) b << "  " << s << "\n";
    b << st2;
  }
  const int64_t per = warp ? kBlock / kWarp : kBlock;
  cuda_emit(label, b.str(), std::max<int64_t>(1, (count + per - 1) / per));
}

// The statements that store v as m's element at idx: in its buffer, and in the output it is stored through.
std::string Renderer::cuda_store(const UOp* m, const Idx& idx, const std::string& v, KGen& g, const std::string& cond) {
  std::string out;
  auto put = [&](const UOp* to, const std::string& at) {
    const std::string& b = buf_.at(to);
    used_.insert(b);
    out += "  " + (cond.empty() ? "" : "if (" + cond + ") ") + (half_.count(to) ? "((__half*)" + b + ")[" + at + "] = nfc_st16(" + v + ");\n" : b + "[" + at + "] = " + v + ";\n");
  };
  auto th = through_.find(m);
  if (th != through_.end()) put(th->second, through_index(m, idx, g));
  if (!unstored_.count(m)) put(m, flat(idx, dims(m)));
  return out;
}

// A kernel of elementwise nodes. A thread computes one element, or, when its neighbours load the same elements (a stencil), 8
// of a column ([run 8]). With a stage, a block computes the stage's nodes for 32 x 32 elements in shared memory, then its own
// for the ones whose neighbours are among them ([stage ...]).
void Renderer::cuda_elementwise(const std::vector<const UOp*>& group) {
  const UOp* n = group[0];
  const size_t R = n->shape.size();
  const std::string ix = ix_;
  const auto sit = stage_of_.find(n);
  const Stage* stage = sit == stage_of_.end() ? nullptr : &sit->second;
  std::string label = std::string(name(n->op)) + " " + name(n->dtype) + to_string(n->shape);
  int stored = 0;
  for (const UOp* m : group) stored += (through_.count(m) ? 1 : 0) + (unstored_.count(m) ? 0 : 1);
  if (group.size() > 1) label += " [" + std::to_string(group.size()) + " nodes, " + std::to_string(stored) + " stored]";
  std::ostringstream b;
  auto cell = [&](const std::vector<const UOp*>& nodes, const Idx& idx, KGen& g, const std::function<void(const UOp*, const std::string&)>& each) {
    for (const UOp* m : nodes) {
      const std::string v = g.bind(ctype(m->dtype), elem_op(m, idx, g));
      local_[m] = v;
      each(m, v);
    }
    for (const UOp* m : nodes) local_.erase(m);
  };
  int64_t blocks = 0;
  if (!stage) {
    // the rows a thread computes: 8 when that saves a third of the loads
    auto generate = [&](int64_t run, std::ostringstream& o, int64_t* threads) {
      KGen g = kgen();
      Idx idx(R, "0");
      int64_t total = 1;
      for (size_t k = 0; k < R; k++) total *= run > 1 && k == R - 2 ? n->shape[k] / run : n->shape[k];
      o << "  const " << ix << " gid = (" << ix << ")blockIdx.x * 256 + threadIdx.x;\n  if (gid >= " << total << ") return;\n";
      int64_t st = 1;
      for (size_t k = R; k-- > 0;) {
        const bool tiled = run > 1 && k == R - 2;
        const int64_t size = tiled ? n->shape[k] / run : n->shape[k];
        if (n->shape[k] == 1) continue;
        idx[k] = "i" + std::to_string(k);
        o << "  const " << ix << " " << idx[k] << " = gid";
        if (st > 1) o << " / " << st;
        if (st * size < total) o << " % " << size;
        if (tiled) o << " * " << run;
        o << ";\n";
        if (tiled) g.multiple[idx[k]] = run;
        st *= size;
      }
      std::string stores;
      for (int64_t c = 0; c < run; c++) {
        Idx at = idx;
        if (c) at[R - 2] = g.add(idx[R - 2], c);
        cell(group, at, g, [&](const UOp* m, const std::string& v) { stores += cuda_store(m, at, v, g); });
      }
      for (const std::string& s : g.stmts) o << "  " << s << "\n";
      o << stores;
      *threads = total;
      return g.loads;
    };
    std::ostringstream one, eight;
    int64_t threads = 0, threads8 = 0;
    const int l1 = generate(1, one, &threads);
    if (l1 > 2 && R >= 2 && n->shape[R - 2] % kRun == 0 && generate(kRun, eight, &threads8) * 3 <= l1 * kRun * 2) {
      b << eight.str();
      threads = threads8;
      label += " [run 8]";
    } else {
      b << one.str();
    }
    blocks = (threads + 255) / 256;
  } else {
    const int64_t H = n->shape[R - 2], W = n->shape[R - 1];
    const int64_t bh = kStageRows - stage->lo[0] - stage->hi[0], bw = kStageCols - stage->lo[1] - stage->hi[1];   // a block's own elements
    const int64_t gh = (H + bh - 1) / bh, gw = (W + bw - 1) / bw, margin = 4, pitch = kStageCols + 2 * margin;
    const int64_t outer = numel(n->shape) / H / W;
    blocks = outer * gh * gw;
    label += " [stage of " + std::to_string(stage->nodes.size()) + " nodes]";
    KGen g = kgen();
    Idx idx(R, "0");
    const std::string y = "i" + std::to_string(R - 2), x = "i" + std::to_string(R - 1);
    b << "  const int row = threadIdx.x / " << kStageCols << " * " << kRun << ", col = threadIdx.x % " << kStageCols << ";\n";
    b << "  const " << ix << " " << x << " = (" << ix << ")(blockIdx.x % " << gw << ") * " << bw << " + col;\n";
    b << "  const " << ix << " " << y << " = (" << ix << ")(blockIdx.x / " << gw << " % " << gh << ") * " << bh << " + row;\n";
    int64_t st = gw * gh;
    for (size_t k = R - 2; k-- > 0;) {
      if (n->shape[k] == 1) continue;
      idx[k] = "i" + std::to_string(k);
      b << "  const " << ix << " " << idx[k] << " = (" << ix << ")(blockIdx.x / " << st << " % " << n->shape[k] << ");\n";
      st *= n->shape[k];
    }
    int64_t mult = kRun;
    while (bh % mult) mult /= 2;
    g.multiple[y] = mult;
    b << "  const int cell = (row + " << margin << ") * " << pitch << " + col + " << margin << ";\n";
    // the element of row c of the thread's run is (y + c - lo, x - lo); its place in shared memory is cell + c * pitch
    auto at_row = [&](int64_t c) {
      Idx at = idx;
      at[R - 2] = g.add(y, c - stage->lo[0]);
      at[R - 1] = g.add(x, -stage->lo[1]);
      g.inside = {{g.within(at[R - 2], H), y}, {g.within(at[R - 1], W), x}};
      return at;
    };
    size_t done = 0;
    auto flush = [&] {
      for (; done < g.stmts.size(); done++) b << "  " << g.stmts[done] << "\n";
    };
    std::map<const UOp*, std::string> names;
    std::string stores;
    for (int64_t c = 0; c < kRun; c++) {
      const Idx at = at_row(c);
      const std::string in = g.inside[0].first + " && " + g.inside[1].first;
      cell(stage->nodes, at, g, [&](const UOp* m, const std::string& v) {
        if (!staged_.count(m)) return;
        if (!names.count(m)) {
          const std::string nm = "s" + std::to_string(names.size());
          names[m] = nm;
          b << "  __shared__ " << ctype(m->dtype) << " " << nm << "[" << (kStageRows + 2 * margin) * pitch << "];\n";
        }
        stores += "  " + names[m] + "[cell + " + std::to_string(c * pitch) + "] = " + in + " ? " + v + " : (" + ctype(m->dtype) + ")0;\n";
      });
    }
    flush();
    b << stores << "  __syncthreads();\n";
    for (const auto& nm : names) shared_[nm.first] = Shared{nm.second, "cell", {y, x}, {stage->lo[0], stage->lo[1]}, pitch, &n->shape};
    stores.clear();
    for (int64_t c = 0; c < kRun; c++) {
      const Idx at = at_row(c);
      // its own elements: inside the tensor, and not of the rows and columns around the block's
      const std::string own = g.bind("bool", "(uint32_t)(row + " + std::to_string(c - stage->lo[0]) + ") < " + std::to_string(bh) + "u && (uint32_t)(col - " +
                                                 std::to_string(stage->lo[1]) + ") < " + std::to_string(bw) + "u && " + g.inside[0].first + " && " + g.inside[1].first);
      cell(group, at, g, [&](const UOp* m, const std::string& v) { stores += cuda_store(m, at, v, g, own); });
    }
    flush();
    b << stores;
    shared_.clear();
  }
  cuda_emit(label, b.str(), std::max<int64_t>(1, blocks), stage ? static_cast<int>(kStageRows / kRun * kStageCols) : 256);
}

// Adds a kernel with this body: its parameters are the buffers in used_.
void Renderer::cuda_emit(const std::string& label, const std::string& body, int64_t blocks, int threads) {
  CudaKernel k;
  k.name = "k" + std::to_string(cur_kernel_);
  k.label = label;
  k.threads = threads;
  k.blocks = blocks;
  const int ni = static_cast<int>(inputs_.size()), no = static_cast<int>(prog_.outputs.size());
  std::vector<std::pair<int, std::string>> params;
  std::ostringstream decl;
  bool arena = false;
  for (const std::string& u : used_) {
    if (u.rfind("in_", 0) == 0) {
      const int i = std::stoi(u.substr(3));
      params.push_back({i, std::string("const ") + ctype(inputs_[static_cast<size_t>(i)].dtype) + "* __restrict__ " + u});
    } else if (u[0] == 'o') {
      params.push_back({ni + std::stoi(u.substr(1)), std::string(ctype(buf_dtype_.at(u))) + "* __restrict__ " + u});
    } else {
      arena = true;
      const std::string T = ctype(buf_dtype_.at(u));
      decl << "  " << T << "* " << u << " = (" << T << "*)(arena + NFC_OFF" << u.substr(3) << ");\n";
    }
  }
  if (arena) params.push_back({ni + no, "uint8_t* __restrict__ arena"});
  std::sort(params.begin(), params.end());
  std::string list;
  for (const auto& pr : params) {
    list += (list.empty() ? "" : ", ") + pr.second;
    k.args.push_back(pr.first);
  }
  cl_src_ << "__global__ void " << k.name << "(" << list << ") {  /* " << k.label << " */\n" << decl.str() << body << "}\n\n";
  cuda_prog_.kernels.push_back(k);
  prog_.kernel_names.push_back(k.label);
  prog_.kernels++;
}

void Renderer::cuda_finish(const std::vector<const UOp*>& temps, const ArenaPlan& plan, const std::vector<std::pair<const UOp*, int>>& dup,
                           const std::unordered_map<const UOp*, int>& out_slot) {
  const int ni = static_cast<int>(inputs_.size()), no = static_cast<int>(prog_.outputs.size());
  for (const auto& kv : out_slot) if (half_.count(kv.first)) prog_.outputs[static_cast<size_t>(kv.second)].half = 'h';
  std::ostringstream src;
  src << "/* generated by nfcuop (render_cuda): " << prog_.kernels << " kernel(s), " << temps.size() << " intermediate buffer(s) ("
      << prog_.arena_bytes << " arena byte(s)) */\n"
      << "#include <cuda_runtime.h>\n#include <math.h>\n#include <stdint.h>\n";
  const bool half = !half_.empty();
  if (half) src << "#include <cuda_fp16.h>\n";
  src << "\n";
  std::string helpers = c_helpers(std::any_of(order_.begin(), order_.end(), [](const UOp* u) { return u->dtype == DType::Int8; }));
  const std::string from = "static inline ", to = "static __device__ __forceinline__ ";
  for (size_t at = 0; (at = helpers.find(from, at)) != std::string::npos; at += to.size()) helpers.replace(at, from.size(), to);
  src << helpers
      << to << "float nfc_warp_sum(float v) { for (int d = 16; d > 0; d >>= 1) v = v + __shfl_xor_sync(0xffffffffu, v, d); return v; }\n"
      << to << "float nfc_warp_max(float v) { for (int d = 16; d > 0; d >>= 1) v = nfc_max_f32(v, __shfl_xor_sync(0xffffffffu, v, d)); return v; }\n";
  if (half)
    src << to << "float nfc_ld16(__half h) { return __half2float(h); }\n"
        << to << "__half nfc_st16(float v) { return __float2half_rn(v); }\n";
  src << "\n";
  for (size_t t = 0; t < temps.size(); t++) src << "#define NFC_OFF" << t << " " << plan.offsets.at(planner_name(t)) << "\n";
  src << "\n" << cl_src_.str();
  // the host side: nfcuop_cuda_kernel launches one kernel on the buffers b (inputs, outputs, arena)
  src << "extern \"C\" int nfcuop_cuda_kernel(int k, void* const* b, void* stream) {\n  cudaStream_t s = (cudaStream_t)stream;\n  switch (k) {\n";
  for (size_t k = 0; k < cuda_prog_.kernels.size(); k++) {
    const CudaKernel& kn = cuda_prog_.kernels[k];
    src << "    case " << k << ": " << kn.name << "<<<" << kn.blocks << ", " << kn.threads << ", 0, s>>>(";
    for (size_t a = 0; a < kn.args.size(); a++) {
      const int i = kn.args[a];
      const std::string T = i < ni ? std::string("const ") + ctype(inputs_[static_cast<size_t>(i)].dtype) : i < ni + no ? ctype(prog_.outputs[static_cast<size_t>(i - ni)].dtype) : "uint8_t";
      src << (a ? ", " : "") << "(" << T << "*)b[" << i << "]";
    }
    src << "); break;\n";
  }
  src << "    default: return (int)cudaErrorInvalidValue;\n  }\n  return (int)cudaGetLastError();\n}\n";
  cuda_prog_.source = src.str();
  cuda_prog_.inputs = inputs_;
  cuda_prog_.outputs = prog_.outputs;
  cuda_prog_.arena_bytes = prog_.arena_bytes;
  cuda_prog_.temporaries = static_cast<int>(temps.size());
  for (const auto& d : dup) cuda_prog_.copies.push_back({out_slot.at(d.first), d.second});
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
  if (mtl_)
    for (const UOp* u : order_)
      if (u->dtype == DType::Float64) throw Error(std::string("render_metal: Metal has no Float64 (") + name(u->op) + " " + to_string(u->shape) + ")");
  if (cl_) {   // 32-bit indices when every node fits: GPU integer division is much cheaper in 32 bits
    bool small = true;
    for (const UOp* u : order_) small = small && numel(u->shape) <= INT32_MAX;
    ix_ = small ? "int32_t" : "int64_t";
  }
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
  // OpenCL with XMX: the bases of a matmul's operands are stored, so that its DPAS kernel loads them at strides
  if (cl_ && xmx_)
    for (const UOp* u : order_) {
      MatMul mm;
      // an operand that is not a strided view (heads merged by a reshape) is stored where it stops being one, then retried
      for (int attempt = 0; attempt < 4; attempt++) {
        const UOp* cut = nullptr;
        if (matmul_of(u, &mm, &force_real_, &cut)) {
          // B contiguous along K (x @ w^T) runs at half the speed of B contiguous along N (a lane's column is 8 rows of
          // gathers, or a transposed 2D block read): store the transpose under the operand's broadcast once, then retry.
          // Likewise A contiguous along M (a^T @ b) for A, which wants K.
          auto transpose = [&](const UOp* operand) {
            const UOp* perm = nullptr;
            for (const UOp* x = operand; is_movement(x->op) && !force_real_.count(x); x = x->src[0])
              if (x->op == Op::Permute) perm = x;
            if (perm) force_real_.insert(perm);
            return perm != nullptr;
          };
          // The copy reads and writes the operand once; the product reads it M (or N) / 32 times, so it pays from 256 on (a
          // weight under 2048 tokens does; the [T, T] attention probabilities under a 128-wide head do not). With 16-bit
          // operands a transposed 2D block read loads A^T as fast as the stored copy, so A is not copied; B^T read that way
          // ran at half the speed of the copy (13 against 26 TFLOPS on the B60), so B still is.
          const bool k16 = mm_prec_ != MatmulPrecision::TF32;
          if (mtl_) {   // simdgroup_load reads either operand transposed, so no copy
            for (const UOp* b : {mm.a.base, mm.b.base})
              if (b->op != Op::Var) force_real_.insert(b);
            break;
          }
          // a 16-bit input (half_inputs) is read where it is, with the transposed pair read
          const bool b_half_in = k16 && mm.b.base->op == Op::Var && half_in_.count(mm.b.base->name);
          if (mm.b.st[mm.k] == 1 && mm.b.st[mm.n] != 1 && mm.M >= 256 && !b_half_in && transpose(u->src[0]->src[1])) continue;
          if (mm.a.st[mm.m] == 1 && mm.a.st[mm.k] != 1 && mm.N >= 256 && !(k16 && block2d_surface(mm, mm.a, mm.m, mm.k, mm.M, mm.K)) &&
              transpose(u->src[0]->src[0]))
            continue;
          for (const UOp* b : {mm.a.base, mm.b.base})
            if (b->op != Op::Var) force_real_.insert(b);
          break;
        }
        if (!cut || force_real_.count(cut)) break;
        force_real_.insert(cut);
      }
    }
  // OpenCL: an elementwise node that several kernels read, each at its own elements (an elementwise op or a reduction over
  // it, not a broadcast), is recomputed in each of them rather than stored when it is a few operations on stored nodes. A
  // softmax's x - max and exp then cost no kernel and no round trip through memory of their own: the max, the sum and the
  // division each read the scores, which is what they read from the stored copies before (on the B60 the [2, 6, 2048, 2048]
  // attention scores' add and exp took 1.1 and 0.9 ms of a 11.5 ms layer).
  std::unordered_map<const UOp*, std::vector<const UOp*>> users;
  if (cl_)
    for (const UOp* u : order_) for (const UOp* s : u->src) users[s].push_back(u);
  auto recompute = [&](const UOp* u) {
    if (!is_alu(u->op) || users[u].size() > 3) return false;
    for (const UOp* v : users[u])
      if (!(is_alu(v->op) && v->shape == u->shape) && !is_reduce(v->op)) return false;
    int ops = 0;
    std::unordered_set<const UOp*> seen;
    std::vector<const UOp*> stack{u};
    while (!stack.empty()) {
      const UOp* x = stack.back();
      stack.pop_back();
      if (!seen.insert(x).second || real_.count(x) || x->op == Op::Var || x->op == Op::Const) continue;
      if (!is_movement(x->op) && ++ops > 8) return false;
      stack.insert(stack.end(), x->src.begin(), x->src.end());
    }
    return true;
  };
  // what is stored in a buffer
  if (cuda_) cuda_half(roots, is_root);
  for (const UOp* u : order_) {
    if (cuda_ && !is_root.count(u) && !is_reduce(u->op) && u->op != Op::Const && u->op != Op::Var && light(u)) continue;
    if (u->op == Op::Const || u->op == Op::Var) {
      if (is_root.count(u)) real_.insert(u);  // an output that is a leaf is copied into its output buffer
      continue;
    }
    if (cl_ && !is_root.count(u) && is_movement(u->op) && uses_[u] > 1 && !cheap(u)) {
      // OpenCL: a shared movement op (an operand broadcast to [M, K, N] for two matmuls) stores the node under it, not the
      // broadcast, which can be thousands of times larger
      const UOp* b = u;
      while (is_movement(b->op)) b = b->src[0];
      if (b->op != Op::Var && b->op != Op::Const) real_.insert(b);
      continue;
    }
    if (is_root.count(u) || is_reduce(u->op) || force_real_.count(u)) real_.insert(u);
    else if (uses_[u] > 1 && !cheap(u) && !(cl_ && recompute(u))) real_.insert(u);
  }
  // OpenCL with 16-bit DPAS products: a stored Float32 node that only such products read, each as an operand its 16-bit 2D block
  // read can load, is stored in 16 bits. The products round their operands to 16 bits as they load them, so rounding once
  // where the node is stored gives the same bits, and the products read half the bytes with no conversion: on the B60 the
  // 2048 x 8960 x 1536 projections went from 26 to 42 TFLOPS that way. A kernel reads the stored nodes it reaches through
  // the ones it inlines.
  if (cl_ && xmx_ && mm_prec_ != MatmulPrecision::TF32 && !std::getenv("NFCUOP_OPENCL_NO_HALF")) {
    std::unordered_map<const UOp*, int> reads, gemm_reads, prod_reads;
    for (const UOp* r : order_) {
      if (!real_.count(r) || r->op == Op::Var || r->op == Op::Const) continue;
      std::unordered_set<const UOp*> rd, seen;
      std::vector<const UOp*> stack(r->src.begin(), r->src.end());
      while (!stack.empty()) {
        const UOp* x = stack.back();
        stack.pop_back();
        if (!seen.insert(x).second) continue;
        if (real_.count(x) || x->op == Op::Var || x->op == Op::Const) rd.insert(x);
        else stack.insert(stack.end(), x->src.begin(), x->src.end());
      }
      for (const UOp* x : rd) reads[x]++;
      MatMul mm;
      if (r->op != Op::ReduceSum || !matmul_of(r, &mm, &real_)) continue;
      if ((mm.a.base->op != Op::Var && !real_.count(mm.a.base)) || (mm.b.base->op != Op::Var && !real_.count(mm.b.base))) continue;
      prod_reads[mm.a.base]++;
      if (mm.b.base != mm.a.base) prod_reads[mm.b.base]++;
      const bool ok_a = mtl_ || block2d_surface(mm, mm.a, mm.k, mm.m, mm.K, mm.M, 2) || block2d_surface(mm, mm.a, mm.m, mm.k, mm.M, mm.K, 2),
                 ok_b = mtl_ || block2d_surface(mm, mm.b, mm.n, mm.k, mm.N, mm.K, 2) ||
                        (mm.b.base->op == Op::Var && half_in_.count(mm.b.base->name) && block2d_surface(mm, mm.b, mm.k, mm.n, mm.K, mm.N, 2));
      if (mm.a.base == mm.b.base) {
        if (ok_a && ok_b) gemm_reads[mm.a.base]++;
      } else {
        if (ok_a) gemm_reads[mm.a.base]++;
        if (ok_b) gemm_reads[mm.b.base]++;
      }
    }
    for (const UOp* u : order_)
      if (real_.count(u) && u->dtype == DType::Float32 && !is_root.count(u) && u->op != Op::Var && u->op != Op::Const && reads[u] > 0 &&
          reads[u] == gemm_reads[u])
        half_.insert(u);
    // inputs the caller gives in 16 bits (the caller's buffer holds nothing else): every product that reads one must load it
    // with 16-bit block reads; other kernels (a Gather of an embedding table, a reduction) convert each element as they load it
    for (const UOp* u : order_) {
      if (u->op != Op::Var || !half_in_.count(u->name) || half_.count(u)) continue;
      if (is_root.count(u))   // its readers would read the output's copy (a Float32 buffer) as 16 bits
        throw Error(std::string(mtl_ ? "render_metal" : "render_opencl") + ": half input " + u->name + " is also an output (multiply it by a runtime 1 for a Float32 copy)");
      if (u->dtype != DType::Float32 || reads[u] == 0 || prod_reads[u] != gemm_reads[u])
        throw Error(std::string(mtl_ ? "render_metal" : "render_opencl") + ": half input " + u->name + " is read by " + std::to_string(prod_reads[u] - gemm_reads[u]) +
                    (mtl_ ? " products that are plain loops, or by none" : " products that are not 16-bit DPAS products loading it with block reads"));
      half_.insert(u);
      inputs_[static_cast<size_t>(in_index_.at(u->name))].half = mm_prec_ == MatmulPrecision::BF16 ? 'b' : 'h';
    }
    // outputs stored in 16 bits: a Float32 node with a kernel of its own, given once, read by no other kernel
    for (int i : half_out_) {
      if (i < 0 || i >= static_cast<int>(roots.size())) throw Error("render_opencl: half output " + std::to_string(i) + " is not an output");
      const UOp* r = roots[static_cast<size_t>(i)];
      // (an input's copy too: the other kernels would read the input from the copy's buffer)
      if (r->dtype != DType::Float32 || r->op == Op::Const || !real_.count(r) || reads[r] > 0 ||
          std::count(roots.begin(), roots.end(), r) > 1)
        throw Error("render_opencl: half output " + std::to_string(i) +
                    " must be a Float32 output (an input is copied) that no other kernel reads, given once");
      if (r->op == Op::Var) {
        if (half_.count(r)) throw Error("render_opencl: half output " + std::to_string(i) + " is a half input");
        half_copy_.insert(r);   // the copy kernel stores 16 bits; readers of the input still read Float32
      } else {
        half_.insert(r);
      }
    }
    // the others: a 16-bit copy when a product that reads at least 8 times as many elements as the operand has can use it.
    // Converting in the product cost the 2048 x 8960 x 1536 projections of a layer's backward 40% of their speed on the B60;
    // the copy reads the operand once.
    std::vector<const UOp*> want;
    for (const UOp* r : order_) {
      MatMul mm;
      if (!real_.count(r) || r->op != Op::ReduceSum || dyn_ || !matmul_of(r, &mm, &real_)) continue;
      if ((mm.a.base->op != Op::Var && !real_.count(mm.a.base)) || (mm.b.base->op != Op::Var && !real_.count(mm.b.base))) continue;
      for (int side = 0; side < 2; side++) {
        const UOp* x = side == 0 ? mm.a.base : mm.b.base;
        if (x->dtype != DType::Float32 || half_.count(x) || shadow_.count(x) || !shadow_ok(mm, side == 0)) continue;
        if (mm.a.base == mm.b.base && !(shadow_ok(mm, true) && shadow_ok(mm, false))) continue;
        owned_.emplace_back();
        UOp& c = owned_.back();
        c.op = Op::Reshape;
        c.dtype = x->dtype;
        c.src = {x};
        c.id = x->id;
        c.shape = x->shape;
        c.sym = x->sym;
        shadow_[x] = &c;
        real_.insert(&c);
        half_.insert(&c);
        want.push_back(x);
      }
    }
    if (!want.empty()) {   // each copy right after its operand (an input's first)
      std::vector<const UOp*> o2;
      for (const UOp* x : want) if (x->op == Op::Var) o2.push_back(shadow_.at(x));
      for (const UOp* u : order_) {
        o2.push_back(u);
        auto sh = shadow_.find(u);
        if (sh != shadow_.end() && u->op != Op::Var) o2.push_back(sh->second);
      }
      order_ = std::move(o2);
    }
  }
  if (cuda_) cuda_through(roots);
  // OpenCL row fusion (rowfuse_): a softmax's max and sum and its division are one kernel, a sub-group per row. The
  // reductions run their loops as their own kernels did (the same bits), and the row is read again from the cache rather
  // than from memory: the [2, 6, 2048, 2048] scores were read three times. Metal's is the same with 32 lanes.
  if (cl_ && !dyn_) {
    auto cone = [&](const UOp* from, std::unordered_set<const UOp*>& seen, std::unordered_set<const UOp*>& reads) {
      std::vector<const UOp*> stack(from->src.begin(), from->src.end());
      while (!stack.empty()) {
        const UOp* x = stack.back();
        stack.pop_back();
        if (!seen.insert(x).second) continue;
        if (real_.count(x) || x->op == Op::Var || x->op == Op::Const) reads.insert(x);
        else stack.insert(stack.end(), x->src.begin(), x->src.end());
      }
    };
    std::unordered_map<const UOp*, std::unordered_set<const UOp*>> reads_of;   // real node -> the stored nodes its kernel reads
    std::unordered_map<const UOp*, int> pos;
    for (const UOp* u : order_) {
      pos[u] = static_cast<int>(pos.size());
      if (!real_.count(u) || u->op == Op::Var || u->op == Op::Const) continue;
      std::unordered_set<const UOp*> seen;
      cone(u, seen, reads_of[u]);
    }
    std::unordered_map<const UOp*, int> readers;   // stored node -> kernels that read it
    for (const auto& kv : reads_of) for (const UOp* x : kv.second) readers[x]++;
    auto row_reduce = [&](const UOp* r, const Shape& rows) {
      if (!real_.count(r) || !is_reduce(r->op) || r->dtype != DType::Float32 || is_root.count(r) || half_.count(r) || shadow_.count(r) || fused_.count(r))
        return false;
      const size_t R = rows.size();
      if (r->arg.size() != 1 || r->arg[0] != static_cast<int64_t>(R - 1) || r->src[0]->shape != rows) return false;
      Shape rs = rows;
      rs.back() = 1;
      return r->shape == rs;
    };
    for (const UOp* n : order_) {
      if (!real_.count(n) || is_reduce(n->op) || is_movement(n->op) || n->op == Op::Var || n->op == Op::Const || n->shape.empty() ||
          n->shape.back() < 64 || dual_.count(n) || fused_.count(n) || rowfuse_.count(n) ||
          (mtl_ && numel(n->shape) / n->shape.back() > UINT32_MAX / kMetalLanes))   // (a dispatch has fewer than 2^32 threads)
        continue;
      // the group: the reductions n reads, and those their sources read, each read by no other kernel
      std::vector<const UOp*> group, todo{n};
      std::unordered_set<const UOp*> in_group;
      bool ok = true;
      while (ok && !todo.empty()) {
        const UOp* x = todo.back();
        todo.pop_back();
        for (const UOp* r : reads_of[x]) {
          if (in_group.count(r) || !row_reduce(r, n->shape)) continue;
          in_group.insert(r);
          group.push_back(r);
          todo.push_back(r);
        }
      }
      if (group.empty()) continue;
      for (const UOp* r : group) {   // every kernel that reads r is in the group (n or another of its reductions)
        int inside = reads_of[n].count(r) ? 1 : 0;
        for (const UOp* y : group) inside += reads_of[y].count(r) ? 1 : 0;
        ok = ok && readers[r] == inside;
      }
      if (!ok) continue;
      std::sort(group.begin(), group.end(), [&](const UOp* a, const UOp* b) { return pos[a] < pos[b]; });
      for (const UOp* r : group) fused_.insert(r);
      rowfuse_[n] = group;
    }
    // flash attention: the pattern of Flash, checked in full; anything else keeps its kernels
    if (xmx_ && (mtl_ || mm_prec_ != MatmulPrecision::TF32) && !std::getenv(mtl_ ? "NFCUOP_METAL_NO_FLASH" : "NFCUOP_OPENCL_NO_FLASH"))
      for (const UOp* pv : order_) {
        Flash f{};
        if (!real_.count(pv) || pv->op != Op::ReduceSum || !matmul_of(pv, &f.m2, &real_)) continue;
        f.P = f.m2.a.base;
        auto rf = rowfuse_.find(f.P);
        if (rf == rowfuse_.end() || rf->second.size() != 2 || f.P->op != Op::FDiv || is_root.count(f.P) || readers[f.P] != 1) continue;
        f.mx = rf->second[0];
        f.sm = rf->second[1];
        if (f.mx->op != Op::ReduceMax || f.sm->op != Op::ReduceSum) continue;
        auto strip = [](const UOp* u) { while (is_movement(u->op)) u = u->src[0]; return u; };
        f.E = f.P->src[0];
        if (strip(f.P->src[1]) != f.sm || f.sm->src[0] != f.E || real_.count(f.E) || f.E->op != Op::Exp2 || f.E->src[0]->op != Op::Mul) continue;
        const UOp* sub = f.E->src[0]->src[0];
        const UOp* c = f.E->src[0]->src[1];
        if (sub->op != Op::Sub) std::swap(sub, c);
        f.x = f.mx->src[0];
        if (sub->op != Op::Sub || strip(c)->op != Op::Const || sub->src[0] != f.x || strip(sub->src[1]) != f.mx || real_.count(f.x)) continue;
        // x reads one product, S, through reshapes only (so that an element of S and of P share their flat index)
        bool ok = true;
        std::vector<std::pair<const UOp*, bool>> stack{{f.x, false}};
        std::unordered_set<const UOp*> seen;
        while (ok && !stack.empty()) {
          auto [u, bent] = stack.back();
          stack.pop_back();
          if (u->op == Op::Var || u->op == Op::Const) continue;
          if (real_.count(u)) {
            MatMul mm;
            if (u->op == Op::ReduceSum && matmul_of(u, &mm, &real_)) {
              ok = !bent && (f.S == nullptr || f.S == u);
              f.S = u;
            }
            continue;
          }
          if (!seen.insert(u).second && !bent) continue;
          for (const UOp* x : u->src) stack.push_back({x, bent || (is_movement(u->op) && u->op != Op::Reshape)});
        }
        if (!ok || !f.S || is_root.count(f.S) || half_.count(f.S) || shadow_.count(f.S) || !matmul_of(f.S, &f.m1, &real_)) continue;
        int inside = 0;
        for (const UOp* y : {f.P, f.mx, f.sm}) inside += reads_of[y].count(f.S) ? 1 : 0;
        if (readers[f.S] != inside) continue;
        auto h16 = [&](const MatMul& mm, bool a, const UOp** base) {
          const UOp* b0 = a ? mm.a.base : mm.b.base;
          if (mtl_) {   // any strides, and Float32 too
            auto sh = shadow_.find(b0);
            *base = sh == shadow_.end() || half_.count(b0) ? b0 : sh->second;
            return b0->op == Op::Var || real_.count(b0) > 0;
          }
          if (!(a ? block2d_surface(mm, mm.a, mm.k, mm.m, mm.K, mm.M, 2) : block2d_surface(mm, mm.b, mm.n, mm.k, mm.N, mm.K, 2))) return false;
          if (half_.count(b0)) { *base = b0; return true; }
          auto sh = shadow_.find(b0);
          if (sh == shadow_.end()) return false;
          *base = sh->second;
          return true;
        };
        if (!h16(f.m1, true, &f.q) || !h16(f.m1, false, &f.kt) || !h16(f.m2, false, &f.v)) continue;
        const MatMul &m1 = f.m1, &m2 = f.m2;
        std::vector<int64_t> cst1(f.S->shape.size());
        for (int64_t st = 1, k = static_cast<int64_t>(cst1.size()); k-- > 0;) { cst1[static_cast<size_t>(k)] = st; st *= f.S->shape[static_cast<size_t>(k)]; }
        const int64_t KP = f.P->shape.back();
        ok = m1.M == m2.M && m1.N == m2.K && m1.B == m2.B && m1.batch.size() == m2.batch.size() && m2.a.off == 0 && m2.a.st[m2.k] == 1 &&
             cst1[m1.n] == 1 && cst1[m1.m] == m2.a.st[m2.m] && m2.N <= 128 && KP == m2.K && m2.a.st[m2.m] % KP == 0 &&
             (mtl_ ? m1.K <= 128 && m1.M > 1 && m1.N > 1 && m2.N > 1 : m1.K % 16 == 0 && m2.N % 16 == 0 && m2.K % 64 == 0 && m1.M % 16 == 0);
        for (size_t q = 0; ok && q < m1.batch.size(); q++)
          ok = f.S->shape[m1.batch[q]] == pv->shape[m2.batch[q]] && cst1[m1.batch[q]] == m2.a.st[m2.batch[q]] && m2.a.st[m2.batch[q]] % KP == 0;
        if (!ok) continue;
        flash_[pv] = f;
        flash_skip_.insert(f.S);
        flash_skip_.insert(f.P);
      }
  }
  if (cuda_) {
    root_ = is_root;
    cuda_group(is_root);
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
  std::unordered_set<const UOp*> renamed;   // the outputs of mtl_out_ (ut::matmul ends in a reshape)
  if (mtl_)
    for (const UOp* r : roots) {
      const UOp* x = r;
      while (x->op == Op::Reshape && (x == r || !real_.count(x))) x = x->src[0];
      if (x == r || !real_.count(x) || x->op == Op::Var || x->op == Op::Const || out_slot.count(x) || half_.count(x) || fused_.count(x) || renamed.count(r)) continue;
      if (mtl_out_.emplace(x, r).second) renamed.insert(r);
    }
  std::vector<const UOp*> temps;
  for (const UOp* u : order_) {
    if (mtl_ && flash_skip_.count(u)) continue;   // never stored
    auto th = mtl_out_.find(u);
    if (th != mtl_out_.end()) {
      buf_[u] = "o" + std::to_string(out_slot.at(th->second));
      buf_dtype_[buf_[u]] = u->dtype;
      continue;
    }
    if ((!real_.count(u) && !(cuda_ && root_.count(u))) || unstored_.count(u)) continue;   // (CUDA: an output with no kernel of its own)
    auto os = out_slot.find(u);
    if (os != out_slot.end()) {
      buf_[u] = "o" + std::to_string(os->second);
    } else {
      buf_[u] = "tmp" + std::to_string(temps.size());
      temps.push_back(u);
    }
    buf_dtype_[buf_[u]] = u->dtype;
  }
  prog_.temporaries = static_cast<int>(temps.size());
  // kernels in order; a leaf output is a copy
  for (const std::vector<const UOp*>& group : cuda_groups_) cuda_kernel(group);
  for (const UOp* u : order_) {
    if (cuda_ || !real_.count(u) || dual_.count(u) || fused_.count(u) || flash_skip_.count(u) || renamed.count(u)) continue;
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
    int64_t bytes = numel(u->shape) * (half_.count(u) ? 2 : dtype_bytes(u->dtype));   // a Hexagon program has the integer loops of the graph
    if (!hex_ && !cl_ && !max_bytes(u, bound, !dyn_, &bytes)) {   // Hexagon and OpenCL programs have the integer sizes
      prog_.unplanned++;
      continue;
    }
    const int start = def_.at(u);
    auto lr = last_read_.find(u);
    ArenaTensor at;
    at.name = planner_name(t);
    const int64_t align = cl_ ? kAlignOpenCL : kAlign;
    at.size = (bytes + align - 1) / align * align;
    at.start = start;
    at.end = lr == last_read_.end() ? start : std::max(start, lr->second);
    slot[t] = at.size;
    planned[t] = true;
    tensors.push_back(at);
    prog_.naive_bytes += at.size;
  }
  const ArenaPlan plan = plan_arena(tensors, cl_ ? kAlignOpenCL : kAlign);
  prog_.arena_bytes = plan.arena_bytes;
  // The check that makes a bound safe: each planned intermediate must fit the slot its bound gave it.
  for (size_t t = 0; t < temps.size(); t++) {
    if (!planned[t]) continue;
    const int64_t need = numel(temps[t]->shape) * (half_.count(temps[t]) ? 2 : dtype_bytes(temps[t]->dtype));
    if (need > slot[t]) {
      throw Error("render_c: an intermediate of " + to_string(temps[t]->shape) + " needs " + std::to_string(need) + " bytes, its arena slot has " +
                  std::to_string(slot[t]) + " (a symbol bound is below its size, or a symbolic size was inferred wrongly)");
    }
  }
  if (cuda_) {
    cuda_finish(temps, plan, dup, out_slot);
    return prog_;
  }
  if (cl_) {
    cl_finish(temps, plan, dup, out_slot);
    return prog_;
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
  src << c_helpers(std::any_of(order_.begin(), order_.end(), [](const UOp* u) { return u->dtype == DType::Int8; }));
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

OpenCLProgram render_opencl(const std::vector<const UOp*>& roots, const OpenCLOptions& options) {
  struct Literals {   // OpenCL C's 64-bit literals while this program is rendered
    Literals() { g_opencl_literals = true; }
    ~Literals() { g_opencl_literals = false; }
  } literals;
  Renderer r(false, false, false, true, options.xmx);
  r.set_matmul_precision(options.matmul);
  r.set_half_inputs(options.half_inputs);
  if (!options.half_outputs.empty() && (!options.xmx || options.matmul == MatmulPrecision::TF32))
    throw Error("render_opencl: half outputs need xmx with bf16 or fp16");
  r.set_half_outputs(options.half_outputs);
  r.run(roots);
  OpenCLProgram p = r.take_opencl();
  for (int i : options.half_outputs)
    if (!p.outputs.at(static_cast<size_t>(i)).half) throw Error("render_opencl: half output " + std::to_string(i) + " was not stored in 16 bits");
  for (const std::string& h : options.half_inputs) {
    bool found = false;
    for (const CInput& in : p.inputs) found |= in.name == h && in.half;
    if (!found)
      throw Error("render_opencl: half input " + h + " is not an input read by 16-bit DPAS products (" +
                  (options.xmx && options.matmul != MatmulPrecision::TF32 ? "no such input" : "needs xmx with bf16 or fp16") + ")");
  }
  return p;
}

MetalProgram render_metal(const std::vector<const UOp*>& roots, const MetalOptions& options) {
  struct Literals {
    Literals() { g_opencl_literals = true; }
    ~Literals() { g_opencl_literals = false; }
  } literals;
  Renderer r(false, false, false, true, options.matmul);
  r.set_metal();
  if (options.matmul && options.fp16) r.set_matmul_precision(MatmulPrecision::FP16);
  r.set_half_inputs(options.half_inputs);
  r.run(roots);
  OpenCLProgram c = r.take_opencl();
  for (const std::string& h : options.half_inputs)
    if (std::none_of(c.inputs.begin(), c.inputs.end(), [&](const CInput& in) { return in.name == h && in.half; }))
      throw Error("render_metal: half input " + h + " is not an input (or matmul and fp16 are not both on)");
  MetalProgram p;
  p.source = std::move(c.source);
  p.inputs = std::move(c.inputs);
  p.outputs = std::move(c.outputs);
  p.arena_bytes = c.arena_bytes;
  p.copies = std::move(c.copies);
  p.temporaries = c.temporaries;
  p.matmuls = c.xmx_kernels;
  for (OpenCLKernel& k : c.kernels) {
    MetalKernel m;
    m.name = k.name;
    m.label = k.label;
    m.args = k.args;
    for (int d = 0; d < 3; d++) m.threads[d] = k.global[d], m.group[d] = k.local[d];
    m.matmul = k.xmx;
    m.flops = k.flops;
    p.kernels.push_back(m);
  }
  return p;
}

CudaProgram render_cuda(const std::vector<const UOp*>& roots, const CudaOptions& options) {
  Renderer r(false, false, false, true, false);
  r.set_cuda();
  r.set_half_inputs(options.half_inputs);
  r.set_half_outputs(options.half_outputs);
  r.run(roots);
  return r.take_cuda();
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

namespace {

// The compile cache (NFCUOP_CACHE: a directory, "0" or "off" to turn it off; default <TMPDIR or /tmp>/nfcuop-cache-<uid>): the shared
// library of a program is kept under a hash of its C, the compiler command and the compiler's version, and a later compile of the same
// program (another call, another process, another run of a test) loads it instead of running cc. A hit is used only when the C stored
// beside the library and the command are equal to these ones, so a hash collision cannot give another program.
std::string cache_dir() {
  const char* env = std::getenv("NFCUOP_CACHE");
  if (env && (std::string(env) == "0" || std::string(env) == "off")) return "";
  if (env && *env) return env;
  const char* tmpdir = std::getenv("TMPDIR");
  return std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/nfcuop-cache-" + std::to_string(static_cast<long>(getuid()));
}

uint64_t fnv64(const std::string& s, uint64_t h) {
  for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
  return h;
}

std::string hex64(uint64_t v) {
  char b[17];
  std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(v));
  return b;
}

// `cc --version`'s first line, once per compiler command in this process ("" when it cannot be run)
std::string compiler_version(const std::string& cc) {
  static std::map<std::string, std::string> memo;
  auto it = memo.find(cc);
  if (it != memo.end()) return it->second;
  std::string v;
  if (FILE* f = popen((cc + " --version 2>/dev/null").c_str(), "r")) {
    char line[256];
    if (std::fgets(line, sizeof line, f)) v = line;
    pclose(f);
  }
  return memo[cc] = v;
}

bool write_file_atomic(const std::string& path, const std::string& data) {
  const std::string tmp = path + ".tmp" + std::to_string(static_cast<long>(getpid()));
  { std::ofstream f(tmp, std::ios::binary); f << data; if (!f) { unlink(tmp.c_str()); return false; } }
  return rename(tmp.c_str(), path.c_str()) == 0;
}

}  // namespace

std::shared_ptr<CModule> CModule::compile(const CProgram& p, const std::string& cc_in) {
  std::string cc = cc_in;
  if (cc.empty()) {
    const char* env = std::getenv("NFCUOP_CC");
    cc = env && *env ? env : "cc";
  }
  const bool plain = cc.find("nfcxx") != std::string::npos;  // the nfcxx driver takes -shared and -o; the gcc/clang flags are for cc
  const char* flags = std::getenv("NFCUOP_CFLAGS");   // the optimization flags of cc (default -O2); never fast-math or contraction: the bits are the interpreter's
  const std::string cflags = plain ? " -shared" : std::string(" ") + (flags && *flags ? flags : "-O2") + " -shared -fPIC -ffp-contract=off -fwrapv";
  const std::string cache = cache_dir();
  std::string cmd_id, key, cached_so;
  if (!cache.empty()) {
    cmd_id = cc + cflags + "\n" + compiler_version(cc);
    key = hex64(fnv64(p.source, fnv64(cmd_id, 14695981039346656037ull))) + hex64(fnv64(cmd_id, fnv64(p.source, 0x9e3779b97f4a7c15ull))) + "-" +
          std::to_string(p.source.size());
    cached_so = cache + "/" + key + ".so";
    if (read_file(cache + "/" + key + ".c") == p.source && read_file(cache + "/" + key + ".cmd") == cmd_id) {
      if (void* h = dlopen(cached_so.c_str(), RTLD_NOW | RTLD_LOCAL)) return CModule::from_handle(p, h);
    }
  }
  const char* tmpdir = std::getenv("TMPDIR");
  std::string tmpl = std::string(tmpdir && *tmpdir ? tmpdir : "/tmp") + "/nfcuop-XXXXXX";
  std::vector<char> dir(tmpl.begin(), tmpl.end());
  dir.push_back(0);
  if (!mkdtemp(dir.data())) throw Error("CModule: cannot create a temporary directory");
  const std::string d = dir.data(), c = d + "/prog.c", so = d + "/prog.so", log = d + "/log.txt";
  { std::ofstream f(c); f << p.source; }
  std::string cmd = cc + cflags + " -o " + so + " " + c + (plain ? "" : " -lm") + " > " + log + " 2>&1";
  int rc = std::system(cmd.c_str());
  std::string output = read_file(log);
  auto cleanup = [&] { unlink(c.c_str()); unlink(so.c_str()); unlink(log.c_str()); rmdir(d.c_str()); };
  if (rc != 0) {
    cleanup();
    throw Error("CModule: compiling the generated C failed (" + cc + "):\n" + output);
  }
  std::string load = so;
  if (!cache.empty()) {   // keep the library: the C and the command first, the library last (its presence means the others are there)
    mkdir(cache.c_str(), 0700);
    if (write_file_atomic(cache + "/" + key + ".c", p.source) && write_file_atomic(cache + "/" + key + ".cmd", cmd_id) &&
        rename(so.c_str(), cached_so.c_str()) == 0)
      load = cached_so;
  }
  void* h = dlopen(load.c_str(), RTLD_NOW | RTLD_LOCAL);
  std::string err = h ? "" : dlerror();
  cleanup();
  if (!h) throw Error("CModule: dlopen failed: " + err);
  return CModule::from_handle(p, h);
}

std::shared_ptr<CModule> CModule::from_handle(const CProgram& p, void* h) {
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
