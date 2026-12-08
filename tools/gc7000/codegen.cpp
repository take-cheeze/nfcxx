// SPIR-V to GC7000 (docs/notes/gc7000.md, "The code generator"). One straight-line block, as spirv-opt -O leaves a
// shader without control flow. Each value is a list of scalar places (a lane of a temporary or of a constant-file
// register, or a literal word), so extracts, shuffles, constructs, transposes and copies are renamings and emit
// nothing; arithmetic gets a fresh temporary, and a temporary is reused once no live value names it. The program
// is written in the text form and put through the assembler, so every word is one the assembler checks.
#include "codegen.hpp"

#include <cmath>
#include <cstring>
#include <functional>
#include <set>

#include "isa.hpp"
#include "spirv.hpp"

namespace gc7000 {

using namespace spv;

namespace {

struct C {
  char g = '#';  // 't' a temporary, 'u' a constant-file register, '#' a literal word
  int reg = 0, lane = 0;
  uint32_t w = 0;
  bool operator==(const C &o) const { return g == o.g && (g == '#' ? w == o.w : reg == o.reg && lane == o.lane); }
};
using Val = std::vector<C>;

enum Ty { TF, TS, TU };

struct Src {
  Val v;
  bool neg = false, abs = false;
  bool on = true;
};
static Src none() {
  Src s;
  s.on = false;
  return s;
}
static Src S(const Val &v) {
  Src s;
  s.v = v;
  return s;
}
static Src N(const Val &v) {
  Src s = S(v);
  s.neg = true;
  return s;
}
static C lit(uint32_t w) {
  C c;
  c.w = w;
  return c;
}
static uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

struct Ptr {
  uint32_t var = 0, off = 0, type = 0;
};

struct Gen {
  const Module &m;
  bool frag;
  Compiled &out;
  std::string why;
  std::vector<std::string> prog;

  std::map<uint32_t, Val> val;               // SSA values
  std::map<uint32_t, int> unit;              // sampler values: texture unit
  std::map<uint32_t, int> var_unit;          // sampler variables: first unit
  std::map<uint32_t, Ptr> ptr;               // access chains
  std::map<uint32_t, Val> varval;            // the contents of inputs, uniforms, outputs and function variables
  std::map<uint32_t, std::vector<bool>> written;  // outputs: the scalars stored to
  std::map<uint32_t, int> last_use, var_last;
  std::set<int> pinned;
  int now = 0, maxreg = -1, next_u = 0;
  std::vector<std::array<int, 4>> lits;       // literal registers: the constant-file register, lanes used

  Gen(const Module &mm, bool f, Compiled &o) : m(mm), frag(f), out(o) {}

  bool fail(const std::string &s) {
    if (why.empty()) why = s;
    return false;
  }

  // ---- registers
  std::set<int> live() {
    std::set<int> r(pinned);
    auto add = [&](const Val &v) {
      for (const C &c : v)
        if (c.g == 't') r.insert(c.reg);
    };
    for (auto &[id, v] : val) {
      auto l = last_use.find(id);
      if (l != last_use.end() && l->second >= now) add(v);
    }
    for (auto &[id, v] : varval) {
      const Var &var = m.vars.at(id);
      if (var.storage == SOutput) add(v);
      else {
        auto l = var_last.find(id);
        if (l != var_last.end() && l->second >= now) add(v);
      }
    }
    return r;
  }
  int alloc() {
    std::set<int> l = live();
    for (int r = 0; r < 128; r++)
      if (!l.count(r)) {
        pinned.insert(r);
        maxreg = std::max(maxreg, r);
        return r;
      }
    fail("more than 128 temporaries");
    return 0;
  }
  static Val regval(int reg, int n, char g = 't') {
    Val v;
    for (int i = 0; i < n; i++) {
      C c;
      c.g = g, c.reg = reg, c.lane = i;
      v.push_back(c);
    }
    return v;
  }

  // ---- constants
  int u_reg_count() const { return (int)(out.consts.size() + 3) / 4; }
  // a constant-file register holding every word of `ws`, made if there is none
  int literal(const std::vector<uint32_t> &ws, Val &v) {
    std::vector<uint32_t> d;
    for (uint32_t w : ws)
      if (std::find(d.begin(), d.end(), w) == d.end()) d.push_back(w);
    int reg = -1;
    for (size_t k = 0; k < lits.size() && reg < 0; k++) {
      int r = lits[k][0] >> 8;
      bool all = true;
      for (uint32_t w : d) {
        bool f = false;
        for (int i = 0; i < 4; i++) f |= (lits[k][i] & 1) && out.consts[r * 4 + i].data == w;
        all &= f;
      }
      if (all) reg = r;
    }
    if (reg < 0) {
      reg = u_reg_count();
      out.consts.resize(reg * 4 + 4);
      std::array<int, 4> l{};
      for (size_t i = 0; i < d.size(); i++) out.consts[reg * 4 + i] = {1, d[i]}, l[i] = 1;
      l[0] |= reg << 8;
      lits.push_back(l);
    }
    v.clear();
    for (uint32_t w : ws)
      for (int i = 0; i < 4; i++)
        if (out.consts[reg * 4 + i].kind == 1 && out.consts[reg * 4 + i].data == w) {
          C c;
          c.g = 'u', c.reg = reg, c.lane = i;
          v.push_back(c);
          break;
        }
    return reg;
  }
  static bool imm(uint32_t w, Ty ty, std::string &s) {
    char b[32];
    if (ty == TF) {
      if (w & 0xfff) return false;
      snprintf(b, sizeof b, "#0x%05x:f20", w >> 12);
    } else if (ty == TU) {
      if (w >= 1u << 20) return false;
      snprintf(b, sizeof b, "#0x%05x:u20", w);
    } else {
      int32_t x = (int32_t)w;
      if (x < -(1 << 19) || x >= (1 << 19)) return false;
      snprintf(b, sizeof b, "#0x%05x:s20", w & 0xfffff);
    }
    s = b;
    return true;
  }
  static uint32_t negate(uint32_t w, Ty ty, bool neg, bool abs) {
    if (ty == TF) {
      if (abs) w &= 0x7fffffff;
      if (neg) w ^= 0x80000000;
    } else {
      if (abs) w = (uint32_t)std::abs((int32_t)w);
      if (neg) w = (uint32_t)-(int32_t)w;
    }
    return w;
  }

  // ---- operands
  static std::string swz(const Val &v) {
    std::string s;
    for (int i = 0; i < 4; i++) s += "xyzw"[v[std::min(i, (int)v.size() - 1)].lane];
    return s;
  }
  static std::string mask(int lanes) {
    std::string s;
    for (int i = 0; i < 4; i++) s += lanes >> i & 1 ? "xyzw"[i] : '_';
    return s;
  }
  // a value whose places are all in one register, or all literal: moved together otherwise
  bool one_reg(const Val &v) const {
    for (const C &c : v)
      if (c.g == '#' || c.g != v[0].g || c.reg != v[0].reg) return false;
    return true;
  }
  // the value moved into lanes 0..n-1 of a fresh temporary
  Val gather(const Val &v) {
    int r = alloc();
    std::vector<bool> done(v.size());
    for (size_t i = 0; i < v.size(); i++) {
      if (done[i]) continue;
      Val src;
      int lanes = 0;
      for (size_t j = i; j < v.size(); j++) {
        bool same = v[j].g == v[i].g && (v[i].g == '#' ? v[j].w == v[i].w : v[j].reg == v[i].reg);
        if (!same || done[j]) continue;
        done[j] = true;
        lanes |= 1 << j;
        src.push_back(v[j]);
      }
      // the source lanes laid out by destination lane
      Val laid(4, src[0]);
      for (size_t j = 0, k = 0; j < 4; j++)
        if (lanes >> j & 1) laid[j] = src[k++];
      std::string s;
      if (laid[0].g == '#') {
        if (!imm(laid[0].w, TF, s)) {
          Val lv;
          literal({laid[0].w}, lv);
          s = "u" + std::to_string(lv[0].reg) + "." + swz(lv);
        }
      } else {
        s = std::string(1, laid[0].g) + std::to_string(laid[0].reg) + "." + swz(laid);
      }
      line("mov", "t" + std::to_string(r) + "." + mask(lanes), "void", "void", s);
    }
    return regval(r, (int)v.size());
  }
  // the text of each source, with at most one constant-file register among them (the hardware reads one)
  std::vector<std::string> operands(std::vector<Src> &ss, Ty ty) {
    std::vector<std::string> r(ss.size(), "void");
    // literals first: an immediate if it is one word that fits, else a constant-file register
    for (Src &s : ss) {
      if (!s.on || s.v.empty()) continue;
      bool lits = true;
      for (const C &c : s.v) lits &= c.g == '#';
      if (lits) {
        std::vector<uint32_t> ws;
        for (const C &c : s.v) ws.push_back(negate(c.w, ty, s.neg, s.abs));
        s.neg = s.abs = false;
        bool same = true;
        for (uint32_t w : ws) same &= w == ws[0];
        std::string t;
        if (same && imm(ws[0], ty, t)) {
          s.v = {lit(ws[0])};
          continue;
        }
        literal(ws, s.v);
      } else if (!one_reg(s.v)) {
        s.v = gather(s.v);
      }
    }
    int u = -1;
    for (Src &s : ss) {
      if (!s.on || s.v.empty() || s.v[0].g != 'u') continue;
      if (u < 0) u = s.v[0].reg;
      else if (s.v[0].reg != u) s.v = gather(s.v);
    }
    for (size_t i = 0; i < ss.size(); i++) {
      Src &s = ss[i];
      if (!s.on) continue;
      std::string t;
      if (s.v[0].g == '#') {
        imm(s.v[0].w, ty, t);
      } else {
        t = std::string(1, s.v[0].g) + std::to_string(s.v[0].reg) + "." + swz(s.v);
        if (s.abs) t = "|" + t + "|";
        if (s.neg) t = "-" + t;
      }
      r[i] = t;
    }
    return r;
  }
  void line(const std::string &op, const std::string &dst, const std::string &a, const std::string &b,
            const std::string &c, const std::string &tex = "") {
    std::string s = op + " " + dst + ", " + (tex.empty() ? "" : tex + ", ") + a + ", " + b + ", " + c;
    prog.push_back(s);
  }
  static const char *tyname(Ty t) { return t == TF ? "" : t == TS ? ".s32" : ".u32"; }
  // op[.cond][.type][.sat] dst.mask, s0, s1, s2
  void emit(const std::string &op, const std::string &cond, Ty ty, bool sat, int dreg, int lanes, Src s0, Src s1,
            Src s2) {
    std::vector<Src> ss{s0, s1, s2};
    std::vector<std::string> o = operands(ss, ty);
    std::string name = op + (cond.empty() ? "" : "." + cond) + tyname(ty) + (sat ? ".sat" : "");
    line(name, dreg < 0 ? "void" : "t" + std::to_string(dreg) + "." + mask(lanes), o[0], o[1], o[2]);
  }

  // ---- values
  Val get(uint32_t id) {
    auto v = val.find(id);
    if (v != val.end()) return v->second;
    auto c = m.consts.find(id);
    if (c != m.consts.end()) {
      Val r;
      for (uint32_t w : c->second) r.push_back(lit(w));
      return r;
    }
    fail("value %" + std::to_string(id) + " is not known");
    return Val(4, lit(0));
  }
  Ty ty_of(uint32_t type) const {
    TK k = m.scalar_kind(type);
    return k == T_FLOAT ? TF : k == T_INT && m.is_signed(type) ? TS : TU;
  }
  // the scalars [off, off + n)
  static Val slice(const Val &v, uint32_t off, uint32_t n) {
    if (off + n > v.size()) return Val(n, lit(0));
    return Val(v.begin() + off, v.begin() + off + n);
  }
  uint32_t offset_in(uint32_t type, uint32_t idx, uint32_t &elem) const {
    const Type &t = m.type(type);
    if (t.k == T_STRUCT) {
      uint32_t o = 0;
      for (uint32_t i = 0; i < idx && i < t.members.size(); i++) o += m.scalars(t.members[i]);
      elem = idx < t.members.size() ? t.members[idx] : 0;
      return o;
    }
    elem = t.elem;
    return idx * m.scalars(t.elem);
  }
  // a matrix's columns (a vector or scalar: itself)
  std::vector<Val> columns(const Val &v, uint32_t type) const {
    const Type &t = m.type(type);
    if (t.k != T_MAT) return {v};
    uint32_t rows = m.components(t.elem);
    std::vector<Val> r;
    for (uint32_t c = 0; c < t.count; c++) r.push_back(slice(v, c * rows, rows));
    return r;
  }
  static Val comp(const Val &v, size_t i) { return Val{v[std::min(i, v.size() - 1)]}; }

  // ---- interface
  static uint32_t gl_type(const Module &m, uint32_t type) {
    const Type &t = m.type(type);
    if (t.k == T_MAT) {
      if (t.count == 2 && m.components(t.elem) == 2) return 0x8b5a;
      if (t.count == 3 && m.components(t.elem) == 3) return 0x8b5b;
      if (t.count == 4 && m.components(t.elem) == 4) return 0x8b5c;
      return 0;
    }
    uint32_t n = m.components(type);
    TK k = m.scalar_kind(type);
    if (n < 1 || n > 4) return 0;
    static const uint32_t f[] = {0x1406, 0x8b50, 0x8b51, 0x8b52}, i[] = {0x1404, 0x8b53, 0x8b54, 0x8b55},
                          u[] = {0x1405, 0x8dc6, 0x8dc7, 0x8dc8}, b[] = {0x8b56, 0x8b57, 0x8b58, 0x8b59};
    if (k == T_FLOAT) return f[n - 1];
    if (k == T_BOOL) return b[n - 1];
    return m.is_signed(type) ? i[n - 1] : u[n - 1];
  }
  static uint32_t sampler_gl_type(const Module &m, const Type &img) {
    TK k = m.scalar_kind(img.elem);
    bool s = k == T_INT && m.is_signed(img.elem), u = k == T_INT && !s;
    if (img.depth) return img.dim == 3 ? 0x8dc5 : img.arrayed ? 0x8dc4 : 0x8b62;
    switch (img.dim) {
    case 0: return 0x8b5d;
    case 1: return img.arrayed ? (s ? 0x8dcf : u ? 0x8dd7 : 0x8dc1) : (s ? 0x8dca : u ? 0x8dd2 : 0x8b5e);
    case 2: return s ? 0x8dcb : u ? 0x8dd3 : 0x8b5f;
    default: return s ? 0x8dcc : u ? 0x8dd4 : 0x8b60;
    }
  }

  // a uniform's leaves into the block and constant-file registers; returns its flattened value
  bool uniform_leaves(uint32_t type, const std::string &name, Val &whole, uint32_t &block_off) {
    const Type &t = m.type(type);
    if (t.k == T_STRUCT) {
      for (size_t i = 0; i < t.members.size(); i++) {
        auto n = m.member_names.find((uint64_t)type << 32 | i);
        std::string mn = n == m.member_names.end() ? std::to_string(i) : n->second;
        if (!uniform_leaves(t.members[i], name.empty() ? mn : name + "." + mn, whole, block_off)) return false;
      }
      return true;
    }
    if (t.k == T_ARR && m.type(t.elem).k == T_STRUCT) {
      for (uint32_t i = 0; i < t.count; i++)
        if (!uniform_leaves(t.elem, name + "[" + std::to_string(i) + "]", whole, block_off)) return false;
      return true;
    }
    uint32_t elem = t.k == T_ARR ? t.elem : type, len = t.k == T_ARR ? t.count : 1;
    uint32_t gt = gl_type(m, elem);
    if (!gt) return fail("uniform " + name + " has a type yakogl's uniform list cannot name");
    Uniform un;
    un.name = name, un.off = block_off, un.gl_type = gt, un.array_len = len;
    uint32_t n = gl_type_scalars(gt);
    un.dwords = n * len;
    out.uniforms.push_back(un);
    // each column (a vector) starts a register; scalars share one
    const Type &et = m.type(elem);
    uint32_t unit = et.k == T_MAT ? m.components(et.elem) : m.components(elem);
    int lane = 4;
    for (uint32_t k = 0; k < n * len; k += unit) {
      if (lane + unit > 4 || unit > 1) {
        next_u = std::max(next_u, u_reg_count());
        int reg = next_u++;
        out.consts.resize(reg * 4 + 4);
        whole_reg = reg;
        lane = 0;
      }
      for (uint32_t j = 0; j < unit; j++) {
        out.consts[whole_reg * 4 + lane] = {2, block_off + k + j};
        C c;
        c.g = 'u', c.reg = whole_reg, c.lane = lane++;
        whole.push_back(c);
      }
    }
    block_off += un.dwords;
    return true;
  }
  int whole_reg = 0;

  bool interface() {
    uint32_t block_off = 0;
    int next_unit = 0, next_in = frag ? 1 : 0, slot = 0;
    std::vector<uint32_t> ids_in;
    for (uint32_t id : m.var_order) {
      const Var &v = m.vars.at(id);
      const Type &t = m.type(v.type);
      if (v.storage == SUniformConstant || v.storage == SUniform || v.storage == SPushConstant) {
        const Type &e = t.k == T_ARR ? m.type(t.elem) : t;
        if (e.k == T_SAMPLED || e.k == T_IMAGE) {
          const Type &img = e.k == T_SAMPLED ? m.type(e.elem) : e;
          Uniform un;
          un.name = v.name, un.off = 65535, un.dwords = 1, un.gl_type = sampler_gl_type(m, img);
          un.array_len = t.k == T_ARR ? t.count : 1, un.binding = next_unit;
          out.uniforms.push_back(un);
          var_unit[id] = next_unit;
          next_unit += un.array_len;
          continue;
        }
        bool block = t.k == T_STRUCT && v.storage != SUniformConstant;
        Val whole;
        if (!uniform_leaves(v.type, block ? "" : v.name, whole, block_off)) return false;
        varval[id] = whole;
      } else if (v.storage == SInput) {
        if (v.builtin == BFragCoord) {
          varval[id] = regval(0, 4);
        } else if (v.builtin == BPointCoord) {
          Io io;
          io.reg = next_in++, io.slot = 25, io.comps = 2, io.name = "gl_PointCoord";
          out.in.push_back(io);
          varval[id] = regval(io.reg, 2);
        } else if (v.builtin == BVertexId || v.builtin == BVertexIndex || v.builtin == BInstanceId ||
                   v.builtin == BInstanceIndex) {
          if (var_last.count(id)) ids_in.push_back(id);  // glslang declares both whether read or not
        } else if (v.builtin >= 0) {
          return fail("the built-in input " + std::to_string(v.builtin) + " is not lowered");
        } else {
          uint32_t cols = t.k == T_MAT ? t.count : 1, rows = t.k == T_MAT ? m.components(t.elem) : m.scalars(v.type);
          if (t.k == T_ARR || t.k == T_STRUCT || rows > 4) return fail("input " + v.name + " is an array or struct");
          if (frag && cols > 1) return fail("varying " + v.name + " is a matrix");
          Io io;
          io.reg = next_in, io.comps = (int)rows, io.name = v.name;
          io.slot = frag ? 32 + slot++ : 15 + slot++;
          io.interp = frag && (v.flat || m.scalar_kind(v.type) != T_FLOAT) ? 2 : 0;
          out.in.push_back(io);
          Val w;
          for (uint32_t c = 0; c < cols; c++) {
            Val col = regval(next_in++, (int)rows);
            w.insert(w.end(), col.begin(), col.end());
          }
          varval[id] = w;
        }
      } else if (v.storage == SOutput) {
        if (frag && v.builtin == BFragDepth) return fail("gl_FragDepth is not lowered");
        if (frag && v.location > 0) return fail("an output at location " + std::to_string(v.location));
        if (!frag && v.builtin < 0 && t.k != T_STRUCT) {
          if (t.k == T_ARR || t.k == T_MAT || m.scalars(v.type) > 4) return fail("varying " + v.name + " is not a vector");
        }
        varval[id] = Val(m.scalars(v.type), lit(0));
        written[id] = std::vector<bool>(m.scalars(v.type));
      } else if (v.storage == SPrivate) {
        varval[id] = Val(m.scalars(v.type), lit(0));
      }
    }
    if (!ids_in.empty()) {
      out.id = next_in++;
      for (uint32_t id : ids_in) {
        int b = m.vars.at(id).builtin;
        C c;
        c.g = 't', c.reg = out.id, c.lane = b == BVertexId || b == BVertexIndex ? 0 : 1;
        varval[id] = Val{c};
      }
    }
    maxreg = std::max(maxreg, next_in - 1);
    if (frag) maxreg = std::max(maxreg, 0);
    // literal registers come after the uniforms
    next_u = std::max(next_u, u_reg_count());
    out.consts.resize(next_u * 4);
    return true;
  }

  // ---- instructions
  Ptr pointer(uint32_t id) {
    auto p = ptr.find(id);
    if (p != ptr.end()) return p->second;
    auto v = m.vars.find(id);
    if (v == m.vars.end()) return fail("a pointer that is not a variable"), Ptr{};
    return Ptr{id, 0, v->second.type};
  }

  // lane-wise: dst = op(sources), column by column for matrices
  bool lanewise(const spv::Inst &in, const std::function<void(int, int, const std::vector<Val> &)> &f,
                const std::vector<uint32_t> &srcs) {
    std::vector<std::vector<Val>> cols;
    for (uint32_t s : srcs) cols.push_back(columns(get(s), type_of(s) ? type_of(s) : in.type));
    std::vector<Val> outc = columns(Val(m.scalars(in.type)), in.type);
    Val r;
    for (size_t c = 0; c < outc.size(); c++) {
      int reg = alloc();
      std::vector<Val> args;
      for (auto &sc : cols) args.push_back(sc.size() == outc.size() ? sc[c] : sc[0]);
      int n = (int)outc[c].size();
      f(reg, (1 << n) - 1, args);
      Val rv = regval(reg, n);
      r.insert(r.end(), rv.begin(), rv.end());
    }
    val[in.id] = r;
    return true;
  }
  // one source lane at a time (rcp, rsq, sqrt, exp read a lane and write it to every lane they mask)
  Val per_lane(const std::string &op, const Val &x, bool pair) {
    int reg = alloc();
    int t = pair ? alloc() : -1;
    for (size_t i = 0; i < x.size(); i++) {
      if (pair) {
        emit(op, "", TF, false, t, 3, none(), none(), S(Val{x[i]}));
        emit("mul", "", TF, false, reg, 1 << i, S(regval(t, 1)), S(Val{C{'t', t, 1}}), none());
      } else {
        emit(op, "", TF, false, reg, 1 << i, none(), none(), S(Val{x[i]}));
      }
    }
    return regval(reg, (int)x.size());
  }
  Val mul(const Val &a, const Val &b, bool sat = false) {
    int r = alloc();
    emit("mul", "", TF, sat, r, (1 << std::max(a.size(), b.size())) - 1, S(a), S(b), none());
    return regval(r, (int)std::max(a.size(), b.size()));
  }
  Val add(Src a, Src b, Ty ty = TF) {
    int r = alloc();
    int n = (int)std::max(a.v.size(), b.v.size());
    emit("add", "", ty, false, r, (1 << n) - 1, a, none(), b);
    return regval(r, n);
  }
  Val mad(Src a, Src b, Src c) {
    int r = alloc();
    int n = (int)std::max({a.v.size(), b.v.size(), c.v.size()});
    emit("mad", "", TF, false, r, (1 << n) - 1, a, b, c);
    return regval(r, n);
  }
  Val unary(const std::string &op, Src a, int n, Ty ty = TF) {
    int r = alloc();
    emit(op, "", ty, false, r, (1 << n) - 1, none(), none(), a);
    return regval(r, n);
  }
  Val sel(const std::string &cond, Ty ty, const Val &a, const Val &b, const Val &c) {
    int r = alloc();
    int n = (int)std::max({a.size(), b.size(), c.size()});
    emit("select", cond, ty, false, r, (1 << n) - 1, S(a), S(b), S(c));
    return regval(r, n);
  }
  Val fmin(Ty ty, const Val &a, const Val &b) { return sel("gt", ty, a, b, a); }
  Val fmax(Ty ty, const Val &a, const Val &b) { return sel("lt", ty, a, b, a); }
  Val dot(const Val &a, const Val &b) {
    if (a.size() == 1) return mul(a, b);
    if (a.size() > 4) return fail("a dot product of more than four"), Val{};
    int r = alloc();
    emit("dp" + std::to_string(a.size()), "", TF, false, r, 1, S(a), S(b), none());
    return regval(r, 1);
  }
  Val flit(float f) { return Val{lit(fbits(f))}; }
  Val bool_of(const std::string &cond, Ty ty, const Val &a, const Val &b, bool as_float = false) {
    int r = alloc();
    int n = (int)std::max(a.size(), b.size());
    // cmp's third source is what a true lane gets: 1 for a bool, 1.0 for step(). An immediate is read in the
    // comparison's type, so the integer 1 of a float comparison comes from the constant file.
    Val one = as_float ? flit(1.0f) : Val{lit(1)};
    std::vector<Src> ss{S(a), S(b), S(one)};
    std::vector<std::string> o = operands(ss, ty);
    line("cmp." + cond + tyname(ty), "t" + std::to_string(r) + "." + mask((1 << n) - 1), o[0], o[1], o[2]);
    return regval(r, n);
  }

  bool ext(const spv::Inst &in) {
    uint32_t e = in.a[1];
    auto A = [&](int i) { return get(in.a[2 + i]); };
    Ty ty = ty_of(in.type);
    int n = (int)m.scalars(in.type);
    Val r;
    switch (e) {
    case GFAbs: r = unary("mov", Src{A(0), false, true, true}, n); break;
    case GSAbs: r = unary("iabs", S(A(0)), n, TS); break;
    case GFSign: r = unary("sign", S(A(0)), n); break;
    case GFloor: r = unary("floor", S(A(0)), n); break;
    case GCeil: r = unary("ceil", S(A(0)), n); break;
    case GFract: r = unary("frc", S(A(0)), n); break;
    case GTrunc: {
      Val f = unary("floor", Src{A(0), false, true, true}, n);
      Val s = unary("sign", S(A(0)), n);
      r = mul(f, s);
      break;
    }
    case GRound: case GRoundEven: r = unary("floor", S(add(S(A(0)), S(flit(0.5f)))), n); break;
    case GSin: case GCos: r = per_lane(e == GSin ? "sin" : "cos", mul(A(0), flit((float)(1.0 / M_PI))), true); break;
    case GExp2: r = per_lane("exp", A(0), false); break;
    case GLog2: r = per_lane("log", A(0), true); break;
    case GExp: r = per_lane("exp", mul(A(0), flit((float)M_LOG2E)), false); break;
    case GLog: r = mul(per_lane("log", A(0), true), flit((float)M_LN2)); break;
    case GPow: r = per_lane("exp", mul(per_lane("log", A(0), true), A(1)), false); break;
    case GSqrt: r = per_lane("sqrt", A(0), false); break;
    case GInverseSqrt: r = per_lane("rsq", A(0), false); break;
    case GFMin: case GSMin: case GUMin: r = fmin(ty, A(0), A(1)); break;
    case GFMax: case GSMax: case GUMax: r = fmax(ty, A(0), A(1)); break;
    case GFClamp: case GSClamp: case GUClamp: r = fmin(ty, fmax(ty, A(0), A(1)), A(2)); break;
    case GFMix: r = mad(S(add(S(A(1)), N(A(0)))), S(A(2)), S(A(0))); break;
    case GStep: r = bool_of("ge", TF, A(1), A(0), true); break;
    case GSmoothStep: {
      Val d = per_lane("rcp", add(S(A(1)), N(A(0))), false);
      int t = alloc();
      Val x = add(S(A(2)), N(A(0)));
      emit("mul", "", TF, true, t, (1 << x.size()) - 1, S(x), S(d), none());
      Val tv = regval(t, (int)x.size());
      r = mul(mul(tv, tv), mad(S(tv), S(flit(-2.0f)), S(flit(3.0f))));
      break;
    }
    case GFma: r = mad(S(A(0)), S(A(1)), S(A(2))); break;
    case GLength: r = A(0).size() == 1 ? unary("mov", Src{A(0), false, true, true}, 1)
                                       : per_lane("sqrt", dot(A(0), A(0)), false);
      break;
    case GDistance: {
      Val d = add(S(A(0)), N(A(1)));
      r = d.size() == 1 ? unary("mov", Src{d, false, true, true}, 1) : per_lane("sqrt", dot(d, d), false);
      break;
    }
    case GNormalize: {
      if (A(0).size() == 1) return fail("normalize of a scalar");
      Val k = per_lane("rsq", dot(A(0), A(0)), false);
      r = mul(A(0), k);
      break;
    }
    case GCross: {
      Val a = A(0), b = A(1);
      auto p = [](const Val &v, int i, int j, int k) { return Val{v[i], v[j], v[k]}; };
      Val t = mul(p(a, 1, 2, 0), p(b, 2, 0, 1));
      r = mad(S(p(a, 2, 0, 1)), N(p(b, 1, 2, 0)), S(t));
      break;
    }
    case GReflect: {
      Val i = A(0), nn = A(1);
      Val d = mul(dot(nn, i), flit(2.0f));
      r = mad(N(nn), S(d), S(i));
      break;
    }
    default: return fail("GLSL.std.450 instruction " + std::to_string(e) + " is not lowered");
    }
    val[in.id] = r;
    return true;
  }

  bool sample(const spv::Inst &in) {
    auto u = unit.find(in.a[0]);
    if (u == unit.end()) return fail("a sample of an unknown sampler");
    Val co = get(in.a[1]);
    uint32_t mask = in.a.size() > 2 ? in.a[2] : 0;
    bool proj = in.op == OpImageSampleProjImplicitLod || in.op == OpImageSampleProjExplicitLod;
    std::string op = "texld";
    Src extra = none();
    if (mask & ~3u) return fail("image operands " + std::to_string(mask) + " are not lowered");
    if (mask & 1) op = "texldb", extra = S(get(in.a[3]));
    if (mask & 2) op = "texldl", extra = S(get(in.a[3]));
    if (proj) {
      Val q = per_lane("rcp", Val{co.back()}, false);
      co.pop_back();
      co = mul(co, q);
    }
    int r = alloc();
    std::vector<Src> ss{S(co), extra, none()};
    std::vector<std::string> o = operands(ss, TF);
    line(op, "t" + std::to_string(r) + ".xyzw", o[0], o[1], o[2], "tex" + std::to_string(u->second) + ".xyzw");
    val[in.id] = regval(r, (int)m.scalars(in.type));
    return true;
  }

  bool step(const spv::Inst &in) {
    auto A = [&](int i) { return get(in.a[i]); };
    int n = in.type ? (int)m.scalars(in.type) : 0;
    auto bin = [&](const std::string &op, int s0, int s1, int s2, Ty t, bool neg2 = false) {
      return lanewise(in, [&, op, s0, s1, s2, t, neg2](int reg, int lanes, const std::vector<Val> &a) {
        Src x[3] = {none(), none(), none()};
        x[s0] = S(a[0]);
        if (s1 >= 0) x[s1] = S(a[1]);
        if (neg2 && s1 >= 0) x[s1].neg = true;
        emit(op, "", t, false, reg, lanes, x[0], x[1], x[2]);
      }, s1 >= 0 ? std::vector<uint32_t>{in.a[0], in.a[1]} : std::vector<uint32_t>{in.a[0]});
    };
    switch (in.op) {
    case OpVariable: {
      Val init = in.a.size() > 1 ? get(in.a[1]) : Val(m.scalars(m.vars.at(in.id).type), lit(0));
      varval[in.id] = init;
      return true;
    }
    case OpAccessChain: {
      Ptr p = pointer(in.a[0]);
      for (size_t i = 1; i < in.a.size(); i++) {
        auto c = m.consts.find(in.a[i]);
        if (c == m.consts.end()) return fail("an index that is not a constant");
        uint32_t elem;
        const Type &t = m.type(p.type);
        if ((t.k == T_ARR || t.k == T_VEC || t.k == T_MAT) && c->second[0] >= t.count)
          return fail("an index past its array");
        if (var_unit.count(p.var)) {
          ptr[in.id] = Ptr{p.var, c->second[0], m.type(p.type).elem};
          return true;
        }
        p.off += offset_in(p.type, c->second[0], elem);
        p.type = elem;
      }
      ptr[in.id] = p;
      return true;
    }
    case OpLoad: {
      Ptr p = pointer(in.a[0]);
      if (why.size()) return false;
      auto su = var_unit.find(p.var);
      if (su != var_unit.end()) {
        unit[in.id] = su->second + (int)p.off;
        return true;
      }
      auto v = varval.find(p.var);
      if (v == varval.end()) return fail("a load of a variable this compiler does not hold");
      val[in.id] = slice(v->second, p.off, m.scalars(in.type));
      return true;
    }
    case OpStore: {
      Ptr p = pointer(in.a[0]);
      if (why.size()) return false;
      auto v = varval.find(p.var);
      if (v == varval.end()) return fail("a store to a variable this compiler does not hold");
      Val x = get(in.a[1]);
      for (size_t i = 0; i < x.size() && p.off + i < v->second.size(); i++) v->second[p.off + i] = x[i];
      auto w = written.find(p.var);
      if (w != written.end())
        for (size_t i = 0; i < x.size() && p.off + i < w->second.size(); i++) w->second[p.off + i] = true;
      return true;
    }
    case OpSampledImage: case OpImage: case OpCopyObject: {
      auto u = unit.find(in.a[0]);
      if (u != unit.end()) unit[in.id] = u->second;
      else val[in.id] = A(0);
      return true;
    }
    case OpBitcast: val[in.id] = A(0); return true;
    case OpUndef: val[in.id] = Val(n, lit(0)); return true;
    case OpCompositeExtract: {
      Val v = A(0);
      uint32_t type = type_of(in.a[0]);
      if (!type) return fail("the type of %" + std::to_string(in.a[0]) + " is not known");
      uint32_t off = 0;
      for (size_t i = 1; i < in.a.size(); i++) {
        uint32_t elem;
        off += offset_in(type, in.a[i], elem);
        type = elem;
      }
      val[in.id] = slice(v, off, m.scalars(in.type));
      return true;
    }
    case OpCompositeInsert: {
      Val v = A(1), x = A(0);
      uint32_t type = in.type, off = 0;
      for (size_t i = 2; i < in.a.size(); i++) {
        uint32_t elem;
        off += offset_in(type, in.a[i], elem);
        type = elem;
      }
      for (size_t i = 0; i < x.size() && off + i < v.size(); i++) v[off + i] = x[i];
      val[in.id] = v;
      return true;
    }
    case OpCompositeConstruct: {
      Val v;
      for (uint32_t a : in.a) {
        Val x = get(a);
        v.insert(v.end(), x.begin(), x.end());
      }
      val[in.id] = v;
      return true;
    }
    case OpVectorShuffle: {
      Val a = A(0), b = A(1), v;
      for (size_t i = 2; i < in.a.size(); i++) {
        uint32_t k = in.a[i];
        v.push_back(k == 0xffffffff ? lit(0) : k < a.size() ? a[k] : b[k - a.size()]);
      }
      val[in.id] = v;
      return true;
    }
    case OpTranspose: {
      Val a = A(0), v;
      const Type &t = m.type(in.type);
      uint32_t cols = t.count, rows = m.components(t.elem);  // of the result
      for (uint32_t c = 0; c < cols; c++)
        for (uint32_t r = 0; r < rows; r++) v.push_back(a[r * cols + c]);
      val[in.id] = v;
      return true;
    }
    case OpFAdd: return bin("add", 0, 2, -1, TF);
    case OpFSub: return bin("add", 0, 2, -1, TF, true);
    case OpFMul: return bin("mul", 0, 1, -1, TF);
    case OpIAdd: return bin("add", 0, 2, -1, TS);
    case OpISub: {
      Val nb = A(1);
      Val neg;
      {
        int r = alloc();
        emit("imullo0", "", TS, false, r, (1 << nb.size()) - 1, S(nb), S(Val{lit(0xffffffff)}), none());
        neg = regval(r, (int)nb.size());
      }
      val[in.id] = add(S(A(0)), S(neg), TS);
      return true;
    }
    case OpIMul: return bin("imullo0", 0, 1, -1, TS);
    case OpSNegate: {
      int r = alloc();
      emit("imullo0", "", TS, false, r, (1 << n) - 1, S(A(0)), S(Val{lit(0xffffffff)}), none());
      val[in.id] = regval(r, n);
      return true;
    }
    case OpFNegate:
      return lanewise(in, [&](int reg, int lanes, const std::vector<Val> &a) {
        emit("mov", "", TF, false, reg, lanes, none(), none(), N(a[0]));
      }, {in.a[0]});
    case OpFDiv: {
      Val q = per_lane("rcp", A(1), false);
      val[in.id] = mul(A(0), q);
      return true;
    }
    case OpFMod: {
      Val x = A(0), y = A(1);
      Val q = unary("floor", S(mul(x, per_lane("rcp", y, false))), n);
      val[in.id] = mad(N(y), S(q), S(x));
      return true;
    }
    case OpVectorTimesScalar: val[in.id] = mul(A(0), A(1)); return true;
    case OpMatrixTimesScalar:
      return lanewise(in, [&](int reg, int lanes, const std::vector<Val> &a) {
        emit("mul", "", TF, false, reg, lanes, S(a[0]), S(a[1]), none());
      }, {in.a[0], in.a[1]});
    case OpMatrixTimesVector: val[in.id] = mat_vec(A(0), type_of(in.a[0]), A(1)); return true;
    case OpVectorTimesMatrix: {
      std::vector<Val> cols = columns(A(1), type_of(in.a[1]));
      Val v = A(0);
      int r = alloc();
      for (size_t c = 0; c < cols.size(); c++)
        emit("dp" + std::to_string(v.size()), "", TF, false, r, 1 << c, S(v), S(cols[c]), none());
      val[in.id] = regval(r, (int)cols.size());
      return true;
    }
    case OpMatrixTimesMatrix: {
      std::vector<Val> b = columns(A(1), type_of(in.a[1]));
      Val v;
      for (const Val &c : b) {
        Val x = mat_vec(A(0), type_of(in.a[0]), c);
        v.insert(v.end(), x.begin(), x.end());
      }
      val[in.id] = v;
      return true;
    }
    case OpDot: val[in.id] = dot(A(0), A(1)); return true;
    case OpConvertFToS: case OpConvertFToU: {
      int r = alloc();
      emit("f2i", "", in.op == OpConvertFToS ? TS : TU, false, r, (1 << n) - 1, S(A(0)), none(), none());
      val[in.id] = regval(r, n);
      return true;
    }
    case OpConvertSToF: case OpConvertUToF: {
      int r = alloc();
      emit("i2f", "", in.op == OpConvertSToF ? TS : TU, false, r, (1 << n) - 1, S(A(0)), none(), none());
      val[in.id] = regval(r, n);
      return true;
    }
    case OpBitwiseAnd: case OpLogicalAnd: return bin("and", 0, 2, -1, TU);
    case OpBitwiseOr: case OpLogicalOr: return bin("or", 0, 2, -1, TU);
    case OpBitwiseXor: case OpLogicalNotEqual: return bin("xor", 0, 2, -1, TU);
    case OpShiftLeftLogical: return bin("lshift", 0, 2, -1, TU);
    case OpShiftRightLogical: return bin("rshift", 0, 2, -1, TU);
    case OpShiftRightArithmetic: return bin("rshift", 0, 2, -1, TS);
    case OpNot: val[in.id] = unary("not", S(A(0)), n, TU); return true;
    case OpLogicalNot: {
      int r = alloc();
      emit("xor", "", TU, false, r, (1 << n) - 1, S(A(0)), none(), S(Val{lit(1)}));
      val[in.id] = regval(r, n);
      return true;
    }
    case OpLogicalEqual: val[in.id] = bool_of("eq", TU, A(0), A(1)); return true;
    case OpAny: case OpAll: {
      Val v = A(0), acc{v[0]};
      for (size_t i = 1; i < v.size(); i++) {
        int r = alloc();
        emit(in.op == OpAny ? "or" : "and", "", TU, false, r, 1, S(acc), none(), S(Val{v[i]}));
        acc = regval(r, 1);
      }
      val[in.id] = acc;
      return true;
    }
    case OpSelect: {
      Val c = A(0), a = A(1), b = A(2);
      const Type &t = m.type(in.type);
      if (t.k != T_VEC && t.k != T_BOOL && t.k != T_INT && t.k != T_FLOAT) return fail("a select of a composite");
      val[in.id] = sel("nz", TU, c, a, b);
      return true;
    }
    case OpIEqual: case OpINotEqual: case OpSLessThan: case OpSLessThanEqual: case OpSGreaterThan:
    case OpSGreaterThanEqual: case OpULessThan: case OpULessThanEqual: case OpUGreaterThan:
    case OpUGreaterThanEqual: case OpFOrdEqual: case OpFUnordEqual: case OpFOrdNotEqual: case OpFUnordNotEqual:
    case OpFOrdLessThan: case OpFUnordLessThan: case OpFOrdGreaterThan: case OpFUnordGreaterThan:
    case OpFOrdLessThanEqual: case OpFUnordLessThanEqual: case OpFOrdGreaterThanEqual:
    case OpFUnordGreaterThanEqual: {
      Ty t = in.op >= OpFOrdEqual ? TF : (in.op == OpSLessThan || in.op == OpSLessThanEqual ||
                                          in.op == OpSGreaterThan || in.op == OpSGreaterThanEqual) ? TS : TU;
      Val a = A(0), b = A(1);
      std::string c;
      bool swap = false;
      switch (in.op) {
      case OpIEqual: case OpFOrdEqual: case OpFUnordEqual: c = "eq"; break;
      case OpINotEqual: case OpFOrdNotEqual: case OpFUnordNotEqual: c = "ne"; break;
      case OpSLessThan: case OpULessThan: case OpFOrdLessThan: case OpFUnordLessThan: c = "lt"; break;
      case OpSGreaterThan: case OpUGreaterThan: case OpFOrdGreaterThan: case OpFUnordGreaterThan:
        c = "lt", swap = true;
        break;
      case OpSGreaterThanEqual: case OpUGreaterThanEqual: case OpFOrdGreaterThanEqual:
      case OpFUnordGreaterThanEqual: c = "ge"; break;
      default: c = "ge", swap = true; break;  // a <= b: b >= a
      }
      val[in.id] = swap ? bool_of(c, t, b, a) : bool_of(c, t, a, b);
      return true;
    }
    case OpExtInst:
      if (in.a[0] != m.glsl_ext) return fail("an extended instruction set other than GLSL.std.450");
      return ext(in);
    case OpImageSampleImplicitLod: case OpImageSampleExplicitLod: case OpImageSampleProjImplicitLod:
    case OpImageSampleProjExplicitLod:
      return sample(in);
    case OpKill: line("texkill", "void", "void", "void", "void"); return true;
    case OpReturn: return true;
    case OpPhi: case OpBranch: case OpBranchConditional: case OpSwitch: case OpLoopMerge: case OpSelectionMerge:
      return fail("control flow is not lowered");
    default: return fail("SPIR-V instruction " + std::to_string(in.op) + " is not lowered");
    }
  }
  Val mat_vec(const Val &mat, uint32_t mtype, const Val &v) {
    std::vector<Val> cols = columns(mat, mtype);
    int r = alloc();
    int rows = (int)cols[0].size();
    emit("mul", "", TF, false, r, (1 << rows) - 1, S(cols[0]), S(comp(v, 0)), none());
    for (size_t c = 1; c < cols.size(); c++)
      emit("mad", "", TF, false, r, (1 << rows) - 1, S(cols[c]), S(comp(v, c)), S(regval(r, rows)));
    return regval(r, rows);
  }
  std::map<uint32_t, uint32_t> types;  // result id -> type
  uint32_t type_of(uint32_t id) const {
    auto t = types.find(id);
    if (t != types.end()) return t->second;
    auto c = m.const_type.find(id);
    return c == m.const_type.end() ? 0 : c->second;
  }

  // the value of an output moved into a fresh register
  int place(const Val &v) {
    int r = alloc();
    Val g = v;
    // lanes 0..n-1 of r: moved group by group, as gather does
    std::vector<bool> done(g.size());
    for (size_t i = 0; i < g.size(); i++) {
      if (done[i]) continue;
      int lanes = 0;
      Val laid(4, g[i]);
      for (size_t j = i; j < g.size(); j++) {
        bool same = g[j].g == g[i].g && (g[i].g == '#' ? g[j].w == g[i].w : g[j].reg == g[i].reg);
        if (!same || done[j]) continue;
        done[j] = true, lanes |= 1 << j, laid[j] = g[j];
      }
      std::vector<Src> ss{S(laid)};
      if (g[i].g == '#') ss[0].v = {g[i]};
      std::vector<std::string> o = operands(ss, TF);
      line("mov", "t" + std::to_string(r) + "." + mask(lanes), "void", "void", o[0]);
    }
    return r;
  }

  bool run() {
    if (m.blocks.size() != 1) return fail("control flow is not lowered");
    const std::vector<spv::Inst> &body = m.blocks[0].body;
    std::map<uint32_t, uint32_t> root;
    for (size_t i = 0; i < body.size(); i++) {
      const spv::Inst &in = body[i];
      if (in.id && in.type) types[in.id] = in.type;
      for (uint32_t a : in.a) last_use[a] = (int)i;
      if (in.op == OpAccessChain) root[in.id] = root.count(in.a[0]) ? root[in.a[0]] : in.a[0];
      if (in.op == OpLoad) var_last[root.count(in.a[0]) ? root[in.a[0]] : in.a[0]] = (int)i;
    }
    if (!interface()) return false;
    for (size_t i = 0; i < body.size(); i++) {
      now = (int)i;
      pinned.clear();
      if (!step(body[i]) || !why.empty()) return false;
      if (body[i].op == OpKill) break;
    }
    now = (int)body.size();
    pinned.clear();
    // the outputs
    std::vector<std::pair<std::string, Val>> outs;
    for (uint32_t id : m.var_order) {
      const Var &v = m.vars.at(id);
      if (v.storage != SOutput) continue;
      const Val &w = varval[id];
      const Type &t = m.type(v.type);
      if (t.k == T_STRUCT) {  // gl_PerVertex
        uint32_t off = 0;
        for (size_t i = 0; i < t.members.size(); i++) {
          auto bi = m.member_builtin.find((uint64_t)v.type << 32 | i);
          uint32_t k = m.scalars(t.members[i]);
          bool any = false;
          for (uint32_t j = 0; j < k; j++) any |= written[id][off + j];
          if (bi != m.member_builtin.end() && bi->second == BPosition) out.pos = place(slice(w, off, k));
          else if (bi != m.member_builtin.end() && bi->second == BPointSize && any) out.psize = place(slice(w, off, k));
          else if (any) return fail("a gl_PerVertex member other than gl_Position and gl_PointSize");
          off += k;
        }
      } else if (v.builtin == BPosition) {
        out.pos = place(w);
      } else if (v.builtin == BPointSize) {
        out.psize = place(w);
      } else if (v.builtin >= 0) {
        return fail("the built-in output " + std::to_string(v.builtin) + " is not lowered");
      } else if (frag) {
        out.color = place(w.size() >= 4 ? w : [&] {
          Val x = w;
          while (x.size() < 4) x.push_back(lit(x.size() == 3 ? fbits(1.0f) : 0));
          return x;
        }());
      } else {
        Io io;
        io.reg = place(w), io.slot = 32 + (int)out.out.size(), io.comps = (int)w.size(), io.name = v.name;
        out.out.push_back(io);
      }
    }
    if (!why.empty()) return false;
    if (prog.empty()) prog.push_back("nop void, void, void, void");
    out.temps = maxreg + 1;
    for (const std::string &s : prog) {
      gc7000::Inst i;
      std::string err;
      if (!assemble(s, i, err)) return fail("the assembler refused \"" + s + "\": " + err);
      uint32_t d[4];
      to_dwords(encode(i), d);
      out.code.insert(out.code.end(), d, d + 4);
    }
    return true;
  }
};

}  // namespace

bool compile(const Module &m, bool frag, Compiled &out, std::string &why) {
  out = Compiled();
  out.frag = frag;
  Gen g(m, frag, out);
  bool ok = g.run();
  why = g.why;
  return ok && why.empty();
}

}  // namespace gc7000
