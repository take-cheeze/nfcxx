// SPIR-V to GC7000 (docs/notes/gc7000.md, "The code generator"). The blocks spirv-opt -O leaves, laid out in their
// structured order with branches between them. Each value is a list of scalar places (a lane of a temporary or of a constant-file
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

// the GC7000UL's registers (yakogl's online ABI: NUM_TEMPS is six bits and the part has 64)
constexpr int MAX_TEMPS = 64;

struct Ptr {
  uint32_t var = 0, off = 0, type = 0;
  uint32_t dyn = 0, stride = 0, count = 0;  // an index that is not a constant: its value, the element size and count
};

struct Gen {
  const Module &m;
  bool frag;
  Compiled &out;
  std::string why;
  // the program: each line's text, and for a branch the label it goes to (resolved once the layout is known)
  std::vector<std::pair<std::string, std::string>> prog;
  std::map<std::string, int> label_at;
  bool cf = false;                           // more than one block: variables live in reserved registers
  std::set<int> reserved;                    // lanes of variables, outputs and phis for the whole program
  std::set<uint32_t> storage;                // variables held in reserved registers

  std::map<uint32_t, Val> val;               // SSA values
  std::map<uint32_t, int> unit;              // sampler values: texture unit
  std::map<uint32_t, int> var_unit;          // sampler variables: first unit
  std::map<uint32_t, Ptr> ptr;               // access chains
  std::map<uint32_t, Val> varval;            // the contents of inputs, uniforms, outputs and function variables
  std::map<uint32_t, std::vector<bool>> written;  // outputs: the scalars stored to
  std::map<uint32_t, int> last_use, var_last;
  std::set<int> pinned;                       // lanes (register * 4 + lane) taken by the current instruction
  int now = 0, maxreg = -1, next_u = 0;
  std::vector<std::array<int, 4>> lits;       // literal registers: the constant-file register, lanes used

  Gen(const Module &mm, bool f, Compiled &o) : m(mm), frag(f), out(o) {}

  bool fail(const std::string &s) {
    if (why.empty()) why = s;
    return false;
  }

  // ---- registers
  // the lanes (register * 4 + lane) holding something still needed
  std::set<int> live() {
    std::set<int> r(pinned);
    r.insert(reserved.begin(), reserved.end());
    auto add = [&](const Val &v) {
      for (const C &c : v)
        if (c.g == 't') r.insert(c.reg * 4 + c.lane);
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
  // a register with the lanes of `need` free (the one with the fewest other free lanes): its free lanes
  int pick_reg(const std::set<int> &l, int need, int count) {
    int best = -1, bestfree = 5;
    for (int r = 0; r < MAX_TEMPS; r++) {
      int fr = 0;
      bool ok = true;
      for (int i = 0; i < 4; i++) {
        bool f = !l.count(r * 4 + i);
        fr += f;
        if (need >> i & 1) ok &= f;
      }
      if (ok && fr >= count && fr < bestfree) best = r, bestfree = fr;
    }
    if (best < 0) fail("more than 64 temporaries");
    return std::max(best, 0);
  }
  // n free lanes, in a register partly used if one has room
  Val fresh(int n) {
    std::set<int> l = live();
    int r = pick_reg(l, 0, n);
    Val v;
    for (int i = 0; i < 4 && (int)v.size() < n; i++)
      if (!l.count(r * 4 + i)) {
        C c;
        c.g = 't', c.reg = r, c.lane = i;
        v.push_back(c);
        pinned.insert(r * 4 + i);
      }
    maxreg = std::max(maxreg, r);
    return v;
  }
  // lanes x and y of a register (sin, cos and log write their result as a pair there)
  int fresh_pair() {
    int r = pick_reg(live(), 3, 2);
    pinned.insert(r * 4), pinned.insert(r * 4 + 1);
    maxreg = std::max(maxreg, r);
    return r;
  }
  // places of this instruction no longer needed by it (a value of the program stays live by its own use)
  void unpin(const Val &v) {
    for (const C &c : v)
      if (c.g == 't') pinned.erase(c.reg * 4 + c.lane);
  }
  // n lanes of one register for the whole program (a phi's)
  Val reserve_lanes(int n) {
    Val v = fresh(n);
    unpin(v);
    for (const C &c : v) reserved.insert(c.reg * 4 + c.lane);
    return v;
  }
  // a whole register
  int alloc() {
    int r = pick_reg(live(), 15, 4);
    for (int i = 0; i < 4; i++) pinned.insert(r * 4 + i);
    maxreg = std::max(maxreg, r);
    return r;
  }
  // n consecutive registers for the whole program
  int reserve(int n) {
    std::set<int> l = live();
    for (int r = 0; r + n <= MAX_TEMPS; r++) {
      bool ok = true;
      for (int k = 0; k < n * 4; k++) ok &= !l.count(r * 4 + k);
      if (!ok) continue;
      for (int k = 0; k < n * 4; k++) reserved.insert(r * 4 + k);
      maxreg = std::max(maxreg, r + n - 1);
      return r;
    }
    fail("more than 64 temporaries");
    return 0;
  }
  // the places of a variable held in registers: scalar k in lane k % 4 of register base + k / 4
  static Val storage_places(int base, uint32_t n) {
    Val v;
    for (uint32_t k = 0; k < n; k++) {
      C c;
      c.g = 't', c.reg = base + (int)k / 4, c.lane = (int)k % 4;
      v.push_back(c);
    }
    return v;
  }
  void hold(uint32_t var, const Val &init) {
    uint32_t n = (uint32_t)init.size();
    int base = reserve((int)(n + 3) / 4);
    varval[var] = storage_places(base, n);
    storage.insert(var);
    move_into(varval[var], init);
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
  // `src` moved into the temporary places `dst`: one mov per destination register and source register (or word)
  void move_into(const Val &dst, const Val &src) {
    std::vector<bool> done(dst.size());
    for (size_t i = 0; i < dst.size() && i < src.size(); i++) {
      if (done[i]) continue;
      auto key = [&](size_t j) {
        return dst[j].reg == dst[i].reg && src[j].g == src[i].g &&
               (src[i].g == '#' ? src[j].w == src[i].w : src[j].reg == src[i].reg);
      };
      int lanes = 0;
      Val laid(4, src[i]);
      for (size_t j = i; j < dst.size() && j < src.size(); j++) {
        if (done[j] || !key(j)) continue;
        done[j] = true;
        if (src[j] == dst[j]) continue;  // already there
        lanes |= 1 << dst[j].lane, laid[dst[j].lane] = src[j];
      }
      if (!lanes) continue;
      std::vector<Src> ss{S(src[i].g == '#' ? Val{src[i]} : laid)};
      std::vector<std::string> o = operands(ss, TF);
      line("mov", "t" + std::to_string(dst[i].reg) + "." + mask(lanes), "void", "void", o[0]);
    }
  }
  // the value moved into lanes 0..n-1 of a fresh temporary
  Val gather(const Val &v) {
    Val d = fresh((int)std::min<size_t>(v.size(), 4));
    Val src = v;
    src.resize(d.size());
    move_into(d, src);
    return d;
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
    prog.push_back({s, ""});
  }
  void jump(const std::string &label, const std::string &how = "branch void, void, void, void") {
    prog.push_back({how, label});
  }
  void label(const std::string &l) { label_at[l] = (int)prog.size(); }
  static const char *tyname(Ty t) { return t == TF ? "" : t == TS ? ".s32" : ".u32"; }
  // op[.cond][.type][.sat] dst.mask, s0, s1, s2
  void emit(const std::string &op, const std::string &cond, Ty ty, bool sat, int dreg, int lanes, Src s0, Src s1,
            Src s2) {
    std::vector<Src> ss{s0, s1, s2};
    std::vector<std::string> o = operands(ss, ty);
    std::string name = op + (cond.empty() ? "" : "." + cond) + tyname(ty) + (sat ? ".sat" : "");
    line(name, dreg < 0 ? "void" : "t" + std::to_string(dreg) + "." + mask(lanes), o[0], o[1], o[2]);
  }
  // each source laid out by the destination's lanes: lane d[k] reads scalar k
  static Src laid_out(Src s, const Val &d) {
    if (!s.on || s.v.empty()) return s;
    Val l(4, s.v[0]);
    for (size_t k = 0; k < d.size(); k++) l[d[k].lane] = s.v[std::min(k, s.v.size() - 1)];
    s.v = l;
    return s;
  }
  static int lanes_of(const Val &d) {
    int m = 0;
    for (const C &c : d) m |= 1 << c.lane;
    return m;
  }
  // the destination `d` (places in one register), the sources lane for lane
  void emit(const std::string &op, const std::string &cond, Ty ty, bool sat, const Val &d, Src s0, Src s1, Src s2) {
    emit(op, cond, ty, sat, d[0].reg, lanes_of(d), laid_out(s0, d), laid_out(s1, d), laid_out(s2, d));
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
    // Mesa's numbering: a vec4 slot per element, a matrix a slot per column
    const Type &mt = m.type(elem);
    uint32_t mcols = mt.k == T_MAT ? mt.count : 1, mrows = mt.k == T_MAT ? m.components(mt.elem) : n;
    out.mesa_leaves.push_back({name, mesa_slot, (int)(mcols * len)});
    for (uint32_t k = 0; k < n * len; k++) {
      uint32_t e = k / n, j = k % n;
      out.mesa_index[block_off + k] = (mesa_slot + e * mcols + j / mrows) * 4 + j % mrows;
    }
    mesa_slot += (int)(mcols * len);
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
  int whole_reg = 0, mesa_slot = 0;

  bool interface() {
    uint32_t block_off = 0;
    int next_unit = 0, next_in = frag ? 1 : 0, slot = 0;
    std::vector<uint32_t> ids_in, to_hold;
    for (uint32_t id : m.var_order) {
      const Var &v = m.vars.at(id);
      const Type &t = m.type(v.type);
      if (v.storage == SUniformConstant || v.storage == SUniform || v.storage == SPushConstant) {
        const Type &e = t.k == T_ARR ? m.type(t.elem) : t;
        if (e.k == T_SAMPLED || e.k == T_IMAGE) {
          const Type &img = e.k == T_SAMPLED ? m.type(e.elem) : e;
          Uniform un;
          un.name = v.name, un.off = 65535, un.dwords = 1, un.gl_type = sampler_gl_type(m, img);
          // the texture unit is the declared binding: yakogl's table takes the declared one (gen_shader_table.py,
          // block_samplers); a sampler the shader does not read is left out, as Mesa's compiler leaves it
          int unit_no = v.binding >= 0 ? v.binding : next_unit;
          un.array_len = t.k == T_ARR ? t.count : 1, un.binding = unit_no;
          next_unit = std::max(next_unit, unit_no + (int)un.array_len);
          var_unit[id] = unit_no;
          if (var_last.count(id)) out.uniforms.push_back(un);
          continue;
        }
        if (!var_last.count(id)) continue;  // not read: not in the constant file or the uniform list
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
          // a fragment input nothing reads goes, as Mesa's does (etna_shc.c runs nir_remove_dead_variables on
          // fragment inputs); vertex attributes all stay, one per vertex element
          if (frag && !var_last.count(id)) continue;
          if (v.location >= 0) slot = v.location;  // the slot names the input in yakogl's table
          // a matrix attribute is one row, column k in register reg + k (yakogl's vertex_inputs; Mesa's rows give
          // it four components)
          if (!frag && cols > 1) {
            Io io;
            io.reg = next_in, io.comps = 4, io.name = v.name, io.slot = 15 + slot;
            slot += (int)cols;
            out.in.push_back(io);
            Val w;
            for (uint32_t c = 0; c < cols; c++) {
              Val col = regval(next_in++, (int)rows);
              w.insert(w.end(), col.begin(), col.end());
            }
            varval[id] = w;
            continue;
          }
          // a varying matrix takes a row per column, the first named (as Mesa's rows are)
          Val w;
          for (uint32_t c = 0; c < cols; c++) {
            Io io;
            io.reg = next_in, io.comps = (int)rows, io.name = c ? "" : v.name;
            io.slot = frag ? 32 + slot++ : 15 + slot++;
            io.interp = frag && (v.flat || m.scalar_kind(v.type) != T_FLOAT) ? 2 : 0;
            out.in.push_back(io);
            Val col = regval(next_in++, (int)rows);
            w.insert(w.end(), col.begin(), col.end());
          }
          varval[id] = w;
        }
      } else if (v.storage == SOutput) {
        if (frag && v.builtin == BFragDepth) return fail("gl_FragDepth is not lowered");
        if (frag && v.location > 0) return fail("an output at location " + std::to_string(v.location));
        if (!frag && v.builtin < 0 && t.k != T_STRUCT) {
          bool mat = t.k == T_MAT && t.count <= 4 && m.components(t.elem) <= 4;
          if (t.k == T_ARR || (!mat && m.scalars(v.type) > 4)) return fail("varying " + v.name + " is an array");
        }
        varval[id] = Val(m.scalars(v.type), lit(0));
        written[id] = std::vector<bool>(m.scalars(v.type));
        if (cf) to_hold.push_back(id);
      } else if (v.storage == SPrivate) {
        varval[id] = Val(m.scalars(v.type), lit(0));
        if (cf) to_hold.push_back(id);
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
    // with control flow, outputs and private variables live in registers of their own, zero to start with
    for (uint32_t id : to_hold) hold(id, varval[id]);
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
  bool lanewise(const spv::Inst &in, const std::function<void(const Val &, const std::vector<Val> &)> &f,
                const std::vector<uint32_t> &srcs) {
    std::vector<std::vector<Val>> cols;
    for (uint32_t s : srcs) cols.push_back(columns(get(s), type_of(s) ? type_of(s) : in.type));
    std::vector<Val> outc = columns(Val(m.scalars(in.type)), in.type);
    Val r;
    for (size_t c = 0; c < outc.size(); c++) {
      std::vector<Val> args;
      for (auto &sc : cols) args.push_back(sc.size() == outc.size() ? sc[c] : sc[0]);
      Val rv = fresh((int)outc[c].size());
      f(rv, args);
      r.insert(r.end(), rv.begin(), rv.end());
    }
    val[in.id] = r;
    return true;
  }
  // one source lane at a time (rcp, rsq, sqrt, exp read a lane and write it to every lane they mask)
  Val per_lane(const std::string &op, const Val &x, bool pair) {
    Val d = fresh((int)x.size());
    int t = pair ? fresh_pair() : -1;
    for (size_t i = 0; i < x.size(); i++) {
      if (pair) {
        emit(op, "", TF, false, t, 3, none(), none(), S(Val{x[i]}));
        emit("mul", "", TF, false, Val{d[i]}, S(regval(t, 1)), S(Val{C{'t', t, 1}}), none());
      } else {
        emit(op, "", TF, false, Val{d[i]}, none(), none(), S(Val{x[i]}));
      }
    }
    return d;
  }
  Val mul(const Val &a, const Val &b, bool sat = false) {
    Val d = fresh((int)std::max(a.size(), b.size()));
    emit("mul", "", TF, sat, d, S(a), S(b), none());
    return d;
  }
  Val add(Src a, Src b, Ty ty = TF) {
    Val d = fresh((int)std::max(a.v.size(), b.v.size()));
    emit("add", "", ty, false, d, a, none(), b);
    return d;
  }
  Val mad(Src a, Src b, Src c) {
    Val d = fresh((int)std::max({a.v.size(), b.v.size(), c.v.size()}));
    emit("mad", "", TF, false, d, a, b, c);
    return d;
  }
  Val unary(const std::string &op, Src a, int n, Ty ty = TF) {
    Val d = fresh(n);
    emit(op, "", ty, false, d, none(), none(), a);
    return d;
  }
  Val sel(const std::string &cond, Ty ty, const Val &a, const Val &b, const Val &c) {
    Val d = fresh((int)std::max({a.size(), b.size(), c.size()}));
    emit("select", cond, ty, false, d, S(a), S(b), S(c));
    return d;
  }
  Val fmin(Ty ty, const Val &a, const Val &b) { return sel("gt", ty, a, b, a); }
  Val fmax(Ty ty, const Val &a, const Val &b) { return sel("lt", ty, a, b, a); }
  Val dot(const Val &a, const Val &b) {
    if (a.size() == 1) return mul(a, b);
    if (a.size() > 4) return fail("a dot product of more than four"), Val{};
    Val d = fresh(1);
    emit("dp" + std::to_string(a.size()), "", TF, false, d[0].reg, 1 << d[0].lane, S(a), S(b), none());
    return d;
  }
  Val flit(float f) { return Val{lit(fbits(f))}; }
  Val bool_of(const std::string &cond, Ty ty, const Val &a, const Val &b, bool as_float = false) {
    Val d = fresh((int)std::max(a.size(), b.size()));
    // cmp's third source is what a true lane gets: 1 for a bool, 1.0 for step(). An immediate is read in the
    // comparison's type, so the integer 1 of a float comparison comes from the constant file.
    Val one = as_float ? flit(1.0f) : Val{lit(1)};
    std::vector<Src> ss{laid_out(S(a), d), laid_out(S(b), d), laid_out(S(one), d)};
    std::vector<std::string> o = operands(ss, ty);
    line("cmp." + cond + tyname(ty), "t" + std::to_string(d[0].reg) + "." + mask(lanes_of(d)), o[0], o[1], o[2]);
    return d;
  }

  // a value of more than four scalars four at a time
  Val chunked(size_t n, const std::function<Val(size_t, size_t)> &f) {
    Val r;
    for (size_t a = 0; a < n; a += 4) {
      Val x = f(a, std::min<size_t>(4, n - a));
      r.insert(r.end(), x.begin(), x.end());
    }
    return r;
  }
  // whether the (unsigned) index selects element k of n: an index past the end selects the last, as the
  // reference's access chains do
  Val is_index(const Val &idx, uint32_t k, uint32_t n) {
    if (k + 1 == n) return bool_of("ge", TU, idx, Val{lit(k)});
    return bool_of("eq", TU, idx, Val{lit(k)});
  }
  // element idx of the candidates, by a chain of compare and select
  Val pick(const Val &idx, const std::vector<Val> &cands) {
    Val r = cands[0];
    for (uint32_t k = 1; k < cands.size(); k++) {
      Val c = bool_of("ge", TU, idx, Val{lit(k)});
      Val nr = chunked(r.size(), [&](size_t a, size_t n) { return sel("nz", TU, c, slice(cands[k], a, n), slice(r, a, n)); });
      unpin(c), unpin(r);  // a step's temporaries are free once the next has read them
      r = nr;
    }
    return r;
  }
  Val imul(const Val &a, const Val &b) {
    Val d = fresh((int)std::max(a.size(), b.size()));
    emit("imullo0", "", TS, false, d, S(a), S(b), none());
    return d;
  }
  Val ineg(const Val &a) { return imul(a, Val{lit(0xffffffff)}); }
  Val iadd(const Val &a, const Val &b) { return add(S(a), S(b), TS); }
  Val cvt(const std::string &op, Ty ty, const Val &a) {
    Val d = fresh((int)a.size());
    emit(op, "", ty, false, d, S(a), none(), none());
    return d;
  }
  // integer division and remainder: through floats, then one correction each way (exact while the quotient's
  // float estimate is within one, which holds far past the 2^20 of the tests' values)
  Val idiv(const Val &a, const Val &b, bool sign, int mode) {  // mode 0 quotient, 1 SRem/UMod, 2 SMod
    size_t n = std::max(a.size(), b.size());
    Val aa = sign ? unary("iabs", S(a), (int)n, TS) : a, ab = sign ? unary("iabs", S(b), (int)n, TS) : b;
    Val fa = cvt("i2f", TU, aa), fb = cvt("i2f", TU, ab);
    Val q = cvt("f2i", TU, mul(fa, per_lane("rcp", fb, false)));
    Val r = iadd(aa, ineg(imul(q, ab)));
    Val c = bool_of("lt", TS, r, Val{lit(0)});  // q one too big
    q = iadd(q, ineg(c)), r = iadd(r, imul(c, ab));
    c = bool_of("ge", TU, r, ab);  // q one too small
    q = iadd(q, c), r = iadd(r, ineg(imul(c, ab)));
    if (mode == 0) {
      if (!sign) return q;
      Val neg = bool_of("lt", TS, xor_(a, b), Val{lit(0)});
      return sel("nz", TU, neg, ineg(q), q);
    }
    if (!sign) return r;
    r = sel("nz", TU, bool_of("lt", TS, a, Val{lit(0)}), ineg(r), r);
    if (mode == 2) {  // the divisor's sign: add the divisor when the signs differ and r is not 0
      Val d = and_(bool_of("ne", TS, r, Val{lit(0)}), bool_of("lt", TS, xor_(r, b), Val{lit(0)}));
      r = iadd(r, imul(d, b));
    }
    return r;
  }
  Val xor_(const Val &a, const Val &b) {
    Val d = fresh((int)std::max(a.size(), b.size()));
    emit("xor", "", TU, false, d, S(a), none(), S(b));
    return d;
  }
  Val and_(const Val &a, const Val &b) {
    Val d = fresh((int)std::max(a.size(), b.size()));
    emit("and", "", TU, false, d, S(a), none(), S(b));
    return d;
  }
  // atan2: a polynomial on [0, 1] (Abramowitz and Stegun 4.4.49, error under 1e-7) of min/max of |y| and |x|,
  // then folded into the right octant
  Val atan2(const Val &y, const Val &x) {
    size_t n = std::max(x.size(), y.size());
    Val ax = unary("mov", Src{x, false, true, true}, (int)n), ay = unary("mov", Src{y, false, true, true}, (int)n);
    Val mx = fmax(TF, ax, ay), mn = fmin(TF, ax, ay);
    Val t = mul(mn, per_lane("rcp", mx, false));
    t = sel("nz", TU, bool_of("eq", TF, mx, flit(0.0f)), Val(n, lit(0)), t);  // atan2(0, 0) = 0
    Val t2 = mul(t, t);
    static const float c[] = {0.0028662257f, -0.0161657367f, 0.0429096138f, -0.0752896400f,
                              0.1065626393f, -0.1420889944f, 0.1999355085f, -0.3333314528f, 1.0f};
    Val acc = flit(c[0]);
    for (int i = 1; i < 9; i++) acc = mad(S(t2), S(acc), S(flit(c[i])));
    Val p = mul(acc, t);
    p = sel("nz", TU, bool_of("lt", TF, ax, ay), add(S(flit((float)M_PI_2)), N(p)), p);
    p = sel("nz", TU, bool_of("lt", TF, x, flit(0.0f)), add(S(flit((float)M_PI)), N(p)), p);
    p = sel("nz", TU, bool_of("lt", TF, y, flit(0.0f)), unary("mov", N(p), (int)n), p);
    return p;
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
      Val x = add(S(A(2)), N(A(0)));
      Val tv = mul(x, d, true);
      r = mul(mul(tv, tv), mad(S(tv), S(flit(-2.0f)), S(flit(3.0f))));
      break;
    }
    case GFma: r = mad(S(A(0)), S(A(1)), S(A(2))); break;
    case GAtan2: r = atan2(A(0), A(1)); break;
    case GAtan: r = atan2(A(0), Val(A(0).size(), lit(fbits(1.0f)))); break;
    case GAsin: case GAcos: {  // asin x = atan2(x, sqrt(1 - x^2)), acos x = atan2(sqrt(1 - x^2), x)
      Val x = A(0);
      Val c = per_lane("sqrt", mad(N(x), S(x), S(flit(1.0f))), false);
      r = e == GAsin ? atan2(x, c) : atan2(c, x);
      break;
    }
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
      return lanewise(in, [&, op, s0, s1, s2, t, neg2](const Val &d, const std::vector<Val> &a) {
        Src x[3] = {none(), none(), none()};
        x[s0] = S(a[0]);
        if (s1 >= 0) x[s1] = S(a[1]);
        if (neg2 && s1 >= 0) x[s1].neg = true;
        emit(op, "", t, false, d, x[0], x[1], x[2]);
      }, s1 >= 0 ? std::vector<uint32_t>{in.a[0], in.a[1]} : std::vector<uint32_t>{in.a[0]});
    };
    switch (in.op) {
    case OpVariable: {
      Val init = in.a.size() > 1 ? get(in.a[1]) : Val(m.scalars(m.vars.at(in.id).type), lit(0));
      if (cf) hold(in.id, init);
      else varval[in.id] = init;
      return true;
    }
    case OpAccessChain: {
      Ptr p = pointer(in.a[0]);
      for (size_t i = 1; i < in.a.size(); i++) {
        auto c = m.consts.find(in.a[i]);
        uint32_t elem;
        const Type &t = m.type(p.type);
        if (c == m.consts.end()) {
          if (var_unit.count(p.var)) return fail("a sampler array with an index that is not a constant");
          if (p.dyn) return fail("two indices that are not constants");
          if (t.k == T_STRUCT || !t.count) return fail("an index that is not a constant into a struct");
          if (t.count > 64) return fail("an index that is not a constant into more than 64 elements");
          p.dyn = in.a[i], p.stride = m.scalars(t.elem), p.count = t.count, p.type = t.elem;
          continue;
        }
        uint32_t idx = c->second[0];
        if (t.k != T_STRUCT && t.count && idx >= t.count) idx = t.count - 1;  // clamped, as the reference does
        if (var_unit.count(p.var)) {
          ptr[in.id] = Ptr{p.var, idx, m.type(p.type).elem};
          return true;
        }
        p.off += offset_in(p.type, idx, elem);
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
      if (p.dyn) {
        std::vector<Val> cands;
        for (uint32_t k = 0; k < p.count; k++) cands.push_back(slice(v->second, p.off + k * p.stride, m.scalars(in.type)));
        val[in.id] = pick(get(p.dyn), cands);
        return true;
      }
      val[in.id] = slice(v->second, p.off, m.scalars(in.type));
      if (storage.count(p.var)) val[in.id] = gather(val[in.id]);  // a later store must not change it
      return true;
    }
    case OpStore: {
      Ptr p = pointer(in.a[0]);
      if (why.size()) return false;
      auto v = varval.find(p.var);
      if (v == varval.end()) return fail("a store to a variable this compiler does not hold");
      Val x = get(in.a[1]);
      if (p.dyn) {
        auto w = written.find(p.var);
        for (uint32_t k = 0; k < p.count; k++) {
          uint32_t off = p.off + k * p.stride;
          Val old = slice(v->second, off, (uint32_t)x.size());
          Val nv = chunked(old.size(), [&](size_t a, size_t n) {
            return sel("nz", TU, is_index(get(p.dyn), k, p.count), slice(x, a, n), slice(old, a, n));
          });
          if (storage.count(p.var)) move_into(old, nv);
          else
            for (size_t i = 0; i < nv.size(); i++) v->second[off + i] = nv[i];
          if (w != written.end())
            for (size_t i = 0; i < x.size(); i++) w->second[off + i] = true;
        }
        return true;
      }
      if (storage.count(p.var)) move_into(slice(v->second, p.off, (uint32_t)x.size()), x);
      else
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
      neg = imul(nb, Val{lit(0xffffffff)});
      val[in.id] = add(S(A(0)), S(neg), TS);
      return true;
    }
    case OpIMul: return bin("imullo0", 0, 1, -1, TS);
    case OpSNegate: {
      val[in.id] = ineg(A(0));
      return true;
    }
    case OpFNegate:
      return lanewise(in, [&](const Val &d, const std::vector<Val> &a) {
        emit("mov", "", TF, false, d, none(), none(), N(a[0]));
      }, {in.a[0]});
    case OpFDiv: {
      Val q = per_lane("rcp", A(1), false);
      val[in.id] = mul(A(0), q);
      return true;
    }
    case OpSDiv: val[in.id] = idiv(A(0), A(1), true, 0); return true;
    case OpUDiv: val[in.id] = idiv(A(0), A(1), false, 0); return true;
    case OpSRem: val[in.id] = idiv(A(0), A(1), true, 1); return true;
    case OpSMod: val[in.id] = idiv(A(0), A(1), true, 2); return true;
    case OpUMod: val[in.id] = idiv(A(0), A(1), false, 1); return true;
    case OpVectorExtractDynamic: {
      Val v = A(0);
      std::vector<Val> cands;
      for (const C &c : v) cands.push_back(Val{c});
      val[in.id] = pick(A(1), cands);
      return true;
    }
    case OpVectorInsertDynamic: {
      Val v = A(0), r;
      for (uint32_t k = 0; k < v.size(); k++) {
        Val e = sel("nz", TU, is_index(A(2), k, (uint32_t)v.size()), A(1), Val{v[k]});
        r.push_back(e[0]);
      }
      val[in.id] = r;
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
      return lanewise(in, [&](const Val &d, const std::vector<Val> &a) {
        emit("mul", "", TF, false, d, S(a[0]), S(a[1]), none());
      }, {in.a[0], in.a[1]});
    case OpMatrixTimesVector: val[in.id] = mat_vec(A(0), type_of(in.a[0]), A(1)); return true;
    case OpVectorTimesMatrix: {
      std::vector<Val> cols = columns(A(1), type_of(in.a[1]));
      Val v = A(0);
      Val d = fresh((int)cols.size());
      for (size_t c = 0; c < cols.size(); c++)
        emit("dp" + std::to_string(v.size()), "", TF, false, d[c].reg, 1 << d[c].lane, S(v), S(cols[c]), none());
      val[in.id] = d;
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
      val[in.id] = cvt("f2i", in.op == OpConvertFToS ? TS : TU, A(0));
      return true;
    }
    case OpConvertSToF: case OpConvertUToF: {
      val[in.id] = cvt("i2f", in.op == OpConvertSToF ? TS : TU, A(0));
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
      val[in.id] = xor_(A(0), Val{lit(1)});
      return true;
    }
    case OpLogicalEqual: val[in.id] = bool_of("eq", TU, A(0), A(1)); return true;
    case OpAny: case OpAll: {
      Val v = A(0), acc{v[0]};
      for (size_t i = 1; i < v.size(); i++) {
        Val d = fresh(1);
        emit(in.op == OpAny ? "or" : "and", "", TU, false, d, S(acc), none(), S(Val{v[i]}));
        acc = d;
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
    case OpKill: out.discard = true, line("texkill", "void", "void", "void", "void"); return true;
    case OpReturn: return true;
    case OpPhi: case OpBranch: case OpBranchConditional: case OpSwitch: case OpLoopMerge: case OpSelectionMerge:
      return fail("control flow is not lowered");
    default: return fail("SPIR-V instruction " + std::to_string(in.op) + " is not lowered");
    }
  }
  Val mat_vec(const Val &mat, uint32_t mtype, const Val &v) {
    std::vector<Val> cols = columns(mat, mtype);
    Val d = fresh((int)cols[0].size());
    emit("mul", "", TF, false, d, S(cols[0]), S(comp(v, 0)), none());
    for (size_t c = 1; c < cols.size(); c++) emit("mad", "", TF, false, d, S(cols[c]), S(comp(v, c)), S(d));
    return d;
  }
  std::map<uint32_t, uint32_t> types;  // result id -> type
  uint32_t type_of(uint32_t id) const {
    auto t = types.find(id);
    if (t != types.end()) return t->second;
    auto c = m.const_type.find(id);
    return c == m.const_type.end() ? 0 : c->second;
  }

  // the register of an output: where it is if it fills lanes 0..n-1 of a register no other output has, else
  // moved into a fresh one (nothing runs after the outputs, so an input's register may serve)
  std::set<int> placed;
  int place(const Val &v) {
    bool there = !v.empty() && v[0].g == 't' && !placed.count(v[0].reg);
    for (size_t i = 0; i < v.size() && there; i++) there = v[i].g == 't' && v[i].reg == v[0].reg && v[i].lane == (int)i;
    int r = there ? v[0].reg : alloc();
    if (!there) move_into(regval(r, (int)v.size()), v);
    placed.insert(r);
    for (int i = 0; i < 4; i++) pinned.insert(r * 4 + i);
    return r;
  }

  // the moves of the phis of `to` for the edge from `from`: through temporaries when a phi's value reads a phi
  // register that the moves write (a loop's rotating values)
  void edge(uint32_t from, uint32_t to) {
    const Block &b = m.blocks[block_index.at(to)];
    std::vector<std::pair<Val, Val>> mv;  // destination, value
    std::set<int> dregs;
    for (const spv::Inst &in : b.body) {
      if (in.op != OpPhi) continue;
      for (size_t k = 0; k + 1 < in.a.size(); k += 2)
        if (in.a[k + 1] == from) mv.push_back({val.at(in.id), get(in.a[k])});
    }
    for (auto &d : mv)
      for (const C &c : d.first) dregs.insert(c.reg * 4 + c.lane);
    bool clash = false;  // a value reads a lane some move writes (other than a scalar staying where it is)
    for (auto &d : mv)
      for (size_t i = 0; i < d.second.size(); i++) {
        const C &c = d.second[i];
        clash |= c.g == 't' && dregs.count(c.reg * 4 + c.lane) && !(i < d.first.size() && c == d.first[i]);
      }
    if (clash)
      for (auto &d : mv) d.second = gather(d.second);
    for (auto &d : mv) move_into(d.first, d.second);
  }
  static std::string L(uint32_t id) { return "b" + std::to_string(id); }
  int stubs = 0;
  std::map<uint32_t, size_t> block_index;

  bool terminator(const spv::Inst &in, uint32_t from) {
    auto has_phi = [&](uint32_t to) {
      for (const spv::Inst &x : m.blocks[block_index.at(to)].body)
        if (x.op == OpPhi) return true;
      return false;
    };
    switch (in.op) {
    case OpBranch: edge(from, in.a[0]), jump(L(in.a[0])); return true;
    case OpBranchConditional: {
      uint32_t t = in.a[1], f = in.a[2];
      std::vector<Src> ss{S(get(in.a[0]))};
      std::vector<std::string> o = operands(ss, TU);
      std::string to_f = has_phi(f) ? "s" + std::to_string(stubs++) : L(f);
      jump(to_f, "branch_unary.not.u32 void, " + o[0] + ", void, void");
      edge(from, t), jump(L(t));
      if (to_f != L(f)) label(to_f), edge(from, f), jump(L(f));
      return true;
    }
    case OpSwitch: {
      std::vector<std::pair<std::string, uint32_t>> cases;
      for (size_t k = 2; k + 1 < in.a.size(); k += 2) {
        std::string st = "s" + std::to_string(stubs++);
        std::vector<Src> ss{S(get(in.a[0])), S(Val{lit(in.a[k])})};
        std::vector<std::string> o = operands(ss, TS);
        jump(st, "branch_binary.eq.s32 void, " + o[0] + ", " + o[1] + ", void");
        cases.push_back({st, in.a[k + 1]});
      }
      edge(from, in.a[1]), jump(L(in.a[1]));
      for (auto &c : cases) label(c.first), edge(from, c.second), jump(L(c.second));
      return true;
    }
    case OpReturn: jump("end"); return true;
    case OpKill: out.discard = true, line("texkill", "void", "void", "void", "void"); return true;
    case OpUnreachable: return true;
    default: return fail("the terminator " + std::to_string(in.op) + " is not lowered");
    }
  }

  // positions over all blocks in order: a value's last use, a loaded variable's last load; a value live into a
  // loop and used in it lives to the loop's last block, which branches back
  bool liveness(std::map<uint32_t, int> &def) {
    std::map<uint32_t, uint32_t> root;
    std::map<uint32_t, std::vector<uint32_t>> chain_ops;
    std::map<uint32_t, int> start, end;
    int pos = 0;
    for (const Block &b : m.blocks) {
      start[b.label] = pos;
      pos += (int)b.body.size();
      end[b.label] = pos - 1;
    }
    pos = 0;
    auto use = [&](std::map<uint32_t, int> &mp, uint32_t id, int at) { mp[id] = std::max(mp.count(id) ? mp[id] : -1, at); };
    for (const Block &b : m.blocks)
      for (const spv::Inst &in : b.body) {
        if (in.id && in.type) types[in.id] = in.type, def[in.id] = pos;
        if (in.op == OpPhi) {
          for (size_t k = 0; k + 1 < in.a.size(); k += 2) use(last_use, in.a[k], end.at(in.a[k + 1]));
        } else {
          for (uint32_t a : in.a) {
            use(last_use, a, pos);
            // an access chain's indices are read where the chain is loaded or stored
            auto ci = chain_ops.find(a);
            if (ci != chain_ops.end())
              for (uint32_t x : ci->second) use(last_use, x, pos);
          }
        }
        if (in.op == OpAccessChain) {
          root[in.id] = root.count(in.a[0]) ? root[in.a[0]] : in.a[0];
          std::vector<uint32_t> ops(in.a.begin() + 1, in.a.end());
          auto base = chain_ops.find(in.a[0]);
          if (base != chain_ops.end()) ops.insert(ops.end(), base->second.begin(), base->second.end());
          chain_ops[in.id] = ops;
        }
        if (in.op == OpLoad) use(var_last, root.count(in.a[0]) ? root[in.a[0]] : in.a[0], pos);
        pos++;
      }
    // loops: a header with OpLoopMerge, and the last block that branches back to it
    std::vector<std::pair<int, int>> loops;
    for (const Block &b : m.blocks) {
      bool header = false;
      for (const spv::Inst &in : b.body) header |= in.op == OpLoopMerge;
      if (!header) continue;
      int last = -1;
      for (const Block &c : m.blocks) {
        const spv::Inst &t = c.body.back();
        bool back = false;
        if (t.op == OpBranch) back = t.a[0] == b.label;
        if (t.op == OpBranchConditional) back = t.a[1] == b.label || t.a[2] == b.label;
        if (back && start[c.label] >= start[b.label]) last = std::max(last, end[c.label]);
      }
      if (last < 0) return fail("a loop with no branch back");
      loops.push_back({start[b.label], last});
    }
    for (bool changed = true; changed;) {
      changed = false;
      for (auto [hs, le] : loops) {
        for (auto &[id, lu] : last_use) {
          int d = def.count(id) ? def[id] : -1;
          if (d < hs && lu >= hs && lu < le) lu = le, changed = true;
        }
        for (auto &[id, lu] : var_last)
          if (lu >= hs && lu < le) lu = le, changed = true;
      }
    }
    return true;
  }

  bool run() {
    cf = m.blocks.size() > 1;
    std::map<uint32_t, int> def;
    for (size_t k = 0; k < m.blocks.size(); k++) block_index[m.blocks[k].label] = k;
    if (!liveness(def)) return false;
    if (!interface()) return false;
    // each phi a register of its own for the whole program
    for (const Block &b : m.blocks)
      for (const spv::Inst &in : b.body)
        if (in.op == OpPhi) {
          uint32_t n = m.scalars(in.type);
          if (n > 4) return fail("a phi of more than four scalars");
          val[in.id] = reserve_lanes((int)n);
        }
    int pos = 0;
    for (const Block &b : m.blocks) {
      label(L(b.label));
      for (const spv::Inst &in : b.body) {
        now = pos++;
        pinned.clear();
        bool last = &in == &b.body.back();
        if (in.op == OpPhi || in.op == OpLoopMerge || in.op == OpSelectionMerge) continue;
        if (cf && last) {
          if (!terminator(in, b.label)) return false;
          continue;
        }
        if (!step(in) || !why.empty()) return false;
        if (!cf && in.op == OpKill) break;
      }
    }
    label("end");
    now = pos;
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
        std::vector<Val> cols = columns(w, v.type);
        int base = v.location >= 0 ? v.location : (int)out.out.size();
        for (size_t c = 0; c < cols.size(); c++) {
          Io io;
          io.reg = place(cols[c]), io.slot = 32 + base + (int)c, io.comps = (int)cols[c].size();
          io.name = c ? "" : v.name;
          out.out.push_back(io);
        }
      }
    }
    if (!why.empty()) return false;
    // a branch to the next line goes; then labels become line numbers
    for (bool again = true; again;) {
      again = false;
      for (size_t k = 0; k < prog.size(); k++) {
        if (prog[k].second.empty() || prog[k].first.compare(0, 11, "branch void") != 0) continue;
        if (label_at.at(prog[k].second) != (int)k + 1) continue;
        prog.erase(prog.begin() + k);
        for (auto &[l, at] : label_at)
          if (at > (int)k) at--;
        again = true;
        break;
      }
    }
    std::vector<std::string> text;
    for (auto &[t, l] : prog) text.push_back(l.empty() ? t : t + ", @" + std::to_string(label_at.at(l)));
    if (text.empty()) text.push_back("nop void, void, void, void");
    out.temps = maxreg + 1;
    for (const std::string &s : text) {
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
