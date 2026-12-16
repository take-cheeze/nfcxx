// A GC7000 shader run on an Env (sim.hpp). The semantics are the ones Mesa's etnaviv compiler and yakogl rely on
// (docs/notes/gc7000.md, "The simulator"); what is not modelled stops the run with its name instead of guessing.
#include "sim.hpp"

#include <cmath>
#include <cstring>

#include "isa.hpp"

namespace gc7000 {

static uint32_t fb(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
static float bf(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

static int sampler_dims(uint32_t gl_type) {
  switch (gl_type) {
  case 0x8b5d: return 1;
  case 0x8b5e: case 0x8b62: case 0x8dca: case 0x8dd2: return 2;
  default: return 3;  // 3D, cube, arrays
  }
}

namespace {
enum Ty { F32, S32, U32 };
using V4 = uint32_t[4];

struct Machine {
  const Compiled &c;
  const Env &env;
  uint32_t t[128][4] = {};
  std::vector<uint32_t> u;    // the constant file, dword by dword
  std::vector<uint32_t> mem;  // the uniform block, the memory `load` reads
  std::map<int, std::pair<std::string, int>> tex;  // unit -> sampler name, dimensions
  std::string err;
  bool killed = false;

  Machine(const Compiled &cc, const Env &e) : c(cc), env(e) {}
  bool fail(const std::string &s) {
    if (err.empty()) err = s;
    return false;
  }

  bool setup() {
    // the uniform block, laid out as the compiler's uniform list says
    std::vector<uint32_t> &block = mem;
    for (const Uniform &un : c.uniforms) {
      if (is_sampler(un.gl_type)) {
        std::string n = un.name;
        if (n.size() > 3 && n.compare(n.size() - 3, 3, "[0]") == 0) n.resize(n.size() - 3);
        for (uint32_t e = 0; e < un.array_len; e++)
          tex[(int)(un.binding + e)] = {un.array_len > 1 ? n + "[" + std::to_string(e) + "]" : n,
                                        sampler_dims(un.gl_type)};
        continue;
      }
      std::string n = un.name;
      if (n.size() > 3 && n.compare(n.size() - 3, 3, "[0]") == 0) n.resize(n.size() - 3);
      auto v = env.uniforms.find(n);
      static const Value unused;  // optimized out of the SPIR-V: the reference never reads it, so it reads 0 here
      const Value &val = v == env.uniforms.end() ? unused : v->second;
      int elem = gl_type_scalars(un.gl_type);
      if (!elem) return fail("uniform " + un.name + " has a type the simulator does not know");
      uint32_t stride = un.array_len ? un.dwords / un.array_len : un.dwords;
      if (block.size() < un.off + un.dwords) block.resize(un.off + un.dwords);
      for (uint32_t e = 0; e < un.array_len; e++)
        for (int j = 0; j < elem; j++) {
          size_t k = (size_t)e * elem + j;
          if (k < val.w.size()) block[un.off + e * stride + j] = val.w[k];
        }
    }
    for (const ConstDword &d : c.consts) {
      if (d.kind == 0) u.push_back(0);
      else if (d.kind == 1) u.push_back(d.data);
      else if (d.kind == 2) u.push_back(d.data < block.size() ? block[d.data] : 0);
      else if (d.kind == 11) u.push_back(0);  // the uniform block's address: it is memory at 0 here (load)
      else return fail("constant file entry of kind " + std::to_string(d.kind) + " is not modelled");
    }
    // inputs
    for (int r = 0; r < 128; r++) t[r][3] = fb(1.0f);  // an attribute's missing components read (0, 0, 0, 1)
    for (int r = 0; r < 128; r++) t[r][0] = t[r][1] = t[r][2] = 0;
    if (c.frag)
      for (int i = 0; i < 4; i++) t[0][i] = fb(env.frag_coord[i]);
    if (!c.frag && c.id != NO_REG) t[c.id][0] = env.vertex_id, t[c.id][1] = env.instance_id;
    for (const Io &io : c.in) {
      if (io.name == "gl_PointCoord") {
        t[io.reg][0] = fb(env.point_coord[0]), t[io.reg][1] = fb(env.point_coord[1]);
        continue;
      }
      auto v = env.inputs.find(io.name);
      if (v == env.inputs.end()) {
        if (io.name.compare(0, 3, "gl_") == 0) return fail("input " + io.name + " is not modelled");
        continue;  // an input the reference does not have: it reads its default
      }
      const Value &val = v->second;
      for (int col = 0; col < val.cols; col++)
        for (int row = 0; row < val.rows && row < 4; row++)
          if ((size_t)(col * val.rows + row) < val.w.size()) t[io.reg + col][row] = val.w[col * val.rows + row];
    }
    return true;
  }

  // a source operand: its four components after swizzle, negate and absolute value
  bool src(const Inst &in, int n, Ty ty, uint32_t out[4]) {
    int base = F_SRC0_USE + 5 * n;
    uint32_t sw = in.v[base + 2], reg = in.v[base + 1], am = in.v[base + 3], grp = in.v[base + 4];
    if (grp == 7) {
      uint32_t v = (am & 1) << 19 | ((sw >> 9) & 1) << 18 | ((sw >> 8) & 1) << 17 | (sw & 0xff) << 9 | reg;
      uint32_t x;
      switch (am >> 1) {
      case 0: x = v << 12; break;                                  // f20: the top 20 bits of an f32
      case 1: x = (uint32_t)((int32_t)(v << 12) >> 12); break;     // s20
      case 2: x = v; break;                                        // u20
      default: return fail("an f16 immediate is not modelled");
      }
      for (int i = 0; i < 4; i++) out[i] = x;
      return true;
    }
    if (am) return fail("an indexed source is not modelled");
    const uint32_t *r;
    if (grp == 0) {
      if (reg >= 128) return fail("temporary register out of range");
      r = t[reg];
    } else if (grp == 2) {
      static uint32_t z[4];
      static uint32_t buf[4];
      if ((size_t)reg * 4 + 3 < u.size() || reg * 4 < u.size()) {
        for (int i = 0; i < 4; i++) buf[i] = reg * 4 + i < u.size() ? u[reg * 4 + i] : 0;
        r = buf;
      } else {
        r = z;
      }
    } else {
      return fail("register group " + std::to_string(grp) + " is not modelled");
    }
    uint32_t tmp[4] = {};  // filled below: the checker treats a loop store to an array as a weak update
    for (int i = 0; i < 4; i++) tmp[i] = r[(sw >> (2 * i)) & 3];
    bool neg = (sw >> 8) & 1, abs = (sw >> 9) & 1;
    for (int i = 0; i < 4; i++) {
      uint32_t x = tmp[i];
      if (ty == F32) {
        if (abs) x &= 0x7fffffff;
        if (neg) x ^= 0x80000000;
      } else {
        if (abs) x = (uint32_t)std::abs((int32_t)x);
        if (neg) x = (uint32_t)-(int32_t)x;
      }
      out[i] = x;
    }
    return true;
  }

  static bool cond(uint32_t cnd, Ty ty, uint32_t a, uint32_t b) {
    auto lt = [&]() { return ty == F32 ? bf(a) < bf(b) : ty == S32 ? (int32_t)a < (int32_t)b : a < b; };
    auto eq = [&]() { return ty == F32 ? bf(a) == bf(b) : a == b; };
    auto z = [&]() { return ty == F32 ? bf(a) == 0.0f : a == 0; };
    auto neg = [&]() { return ty == F32 ? bf(a) < 0 : ty == S32 ? (int32_t)a < 0 : false; };
    switch (cnd) {
    case 0: return true;
    case 1: return !lt() && !eq();             // gt
    case 2: return lt();                       // lt
    case 3: return !lt();                      // ge
    case 4: return lt() || eq();               // le
    case 5: return eq();
    case 6: return !eq();
    case 7: return (a & b) != 0;               // and
    case 8: return (a | b) != 0;               // or
    case 9: return (a ^ b) != 0;               // xor
    case 10: return z();                       // not
    case 11: return !z();                      // nz
    case 12: return !neg();                    // gez
    case 13: return !neg() && !z();            // gz
    case 14: return neg() || z();              // lez
    case 15: return neg();                     // lz
    default: return false;
    }
  }

  bool exec(Result &res) {
    std::vector<Inst> prog;
    for (size_t i = 0; i + 3 < c.code.size(); i += 4) {
      Inst in;
      if (decode(from_dwords(&c.code[i]), in)) return fail("an instruction that does not decode");
      prog.push_back(in);
    }
    size_t pc = 0;
    for (long steps = 0; pc < prog.size(); steps++) {
      if (steps > 200000) return fail("did not finish in 200000 steps");
      const Inst &in = prog[pc];
      const OpDesc &d = op(in.op);
      std::string name = d.name;
      uint32_t type = in.pos(F_TYPE_BIT2) ? (in.v[F_TYPE_BIT2] << 2 | in.v[F_TYPE_BIT01]) : 0;
      Ty ty = type == 0 ? F32 : type == 1 ? S32 : type == 6 ? U32 : (Ty)-1;
      if ((int)ty < 0) return fail(name + " of type " + std::to_string(type) + " is not modelled");
      uint32_t cnd = in.pos(F_COND) ? in.v[F_COND] : 0;
      // the sources the instruction has, in slot order
      uint32_t s[3][4] = {};
      int present[3], np = 0;
      for (int n = 0; n < 3; n++) {
        int base = F_SRC0_USE + 5 * n;
        bool has = in.pos(base + 2) != nullptr && (!in.pos(base) || in.v[base]);
        if (has) {
          if (!src(in, n, ty, s[n])) return false;
          present[np++] = n;
        }
      }
      size_t next = pc + 1;
      uint32_t r[4] = {};
      bool write = in.pos(F_DST) && in.v[F_DST_USE];
      auto F = [](uint32_t x) { return bf(x); };
      auto one = [&]() -> uint32_t * { return s[present[0]]; };  // the single source of a one-source op
      auto per = [&](auto f) {
        for (int i = 0; i < 4; i++) r[i] = f(i);
      };
      if (name == "nop") {
      } else if (name == "mov") {
        per([&](int i) { return s[2][i]; });
      } else if (name == "add") {
        if (ty == F32) per([&](int i) { return fb(F(s[0][i]) + F(s[2][i])); });
        else per([&](int i) { return s[0][i] + s[2][i]; });
      } else if (name == "mul") {
        per([&](int i) { return fb(F(s[0][i]) * F(s[1][i])); });
      } else if (name == "mad") {
        per([&](int i) { return fb(F(s[0][i]) * F(s[1][i]) + F(s[2][i])); });
      } else if (name == "dp2" || name == "dp3" || name == "dp4") {
        int k = name[2] - '0';
        float acc = 0;
        for (int i = 0; i < k; i++) acc += F(s[0][i]) * F(s[1][i]);
        per([&](int) { return fb(acc); });
      } else if (name == "rcp" || name == "rsq" || name == "sqrt" || name == "exp") {
        float x = F(one()[0]);
        float y = name == "rcp" ? 1.0f / x : name == "rsq" ? 1.0f / std::sqrt(x) : name == "sqrt" ? std::sqrt(x)
                                                                                                 : std::exp2(x);
        per([&](int) { return fb(y); });
      } else if (name == "sin" || name == "cos" || name == "log") {
        // a pair of lanes whose product is the result; sin and cos take their argument in units of pi
        float x = F(one()[0]);
        float y = name == "sin" ? std::sin((float)M_PI * x) : name == "cos" ? std::cos((float)M_PI * x) : std::log2(x);
        per([&](int i) { return i & 1 ? fb(1.0f) : fb(y); });
      } else if (name == "frc" || name == "floor" || name == "ceil" || name == "sign") {
        per([&](int i) {
          float x = F(one()[i]);
          return fb(name == "frc" ? x - std::floor(x) : name == "floor" ? std::floor(x) : name == "ceil" ? std::ceil(x)
                                                                     : x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f);
        });
      } else if (name == "select") {
        bool unary = cnd >= 10;
        per([&](int i) { return cond(cnd, ty, s[0][i], unary ? 0 : s[1][i]) ? s[1][i] : s[2][i]; });
        cnd = 0;
      } else if (name == "cmp") {
        per([&](int i) { return cond(cnd, ty, s[0][i], s[1][i]) ? s[2][i] : 0u; });
        cnd = 0;
      } else if (name == "set") {
        per([&](int i) { return cond(cnd, ty, s[0][i], s[1][i]) ? fb(1.0f) : fb(0.0f); });
        cnd = 0;
      } else if (name == "f2i") {
        per([&](int i) {
          float x = F(one()[i]);
          return ty == U32 ? (x <= 0 ? 0u : (uint32_t)x) : (uint32_t)(int32_t)x;
        });
      } else if (name == "i2f") {
        per([&](int i) { return ty == U32 ? fb((float)one()[i]) : fb((float)(int32_t)one()[i]); });
      } else if (name == "iabs") {
        per([&](int i) { return (uint32_t)std::abs((int32_t)one()[i]); });
      } else if (name == "not") {
        per([&](int i) { return ~one()[i]; });
      } else if (name == "and" || name == "or" || name == "xor" || name == "lshift" || name == "rshift" ||
                 name == "imullo0") {
        uint32_t *a = s[present[0]], *b = s[present[1]];
        per([&](int i) {
          uint32_t x = a[i], y = b[i];
          if (name == "and") return x & y;
          if (name == "or") return x | y;
          if (name == "xor") return x ^ y;
          if (name == "lshift") return x << (y & 31);
          if (name == "rshift") return ty == S32 ? (uint32_t)((int32_t)x >> (y & 31)) : x >> (y & 31);
          return x * y;
        });
      } else if (name == "texld" || name == "texldb" || name == "texldl") {
        auto tx = tex.find((int)in.v[F_TEX_ID]);
        if (tx == tex.end()) return fail("texture unit " + std::to_string(in.v[F_TEX_ID]) + " has no sampler");
        float co[4];
        for (int i = 0; i < 4; i++) co[i] = F(s[0][i]);
        float o[4];
        texel(tx->second.first, co, tx->second.second, o);
        uint32_t sw = in.v[F_TEX_SWIZ];
        per([&](int i) { return fb(o[(sw >> (2 * i)) & 3]); });
      } else if (name == "load") {
        // a byte address: src0 + src1; four consecutive dwords
        uint32_t a = s[0][0] + s[1][0];
        if (a % 4) return fail("an unaligned load");
        per([&](int i) { return a / 4 + i < mem.size() ? mem[a / 4 + i] : 0u; });
      } else if (name == "texkill" || name == "texkill_unary" || name == "texkill_binary") {
        if (cond(cnd, ty, s[0][0], s[1][0])) {
          killed = true;
          return true;
        }
        cnd = 0;
      } else if (name == "branch" || name == "branch_unary" || name == "branch_binary") {
        if (cond(cnd, ty, s[0][0], s[1][0])) next = in.v[F_TARGET];
        cnd = 0;
      } else {
        return fail(name + " is not modelled");
      }
      if (cnd) return fail(name + " with a condition is not modelled");
      if (write) {
        uint32_t dst = in.v[F_DST];
        if (dst & 7) return fail("an indexed destination is not modelled");
        uint32_t reg = (dst >> 3) & 0x7f, mask = dst >> 10;
        bool sat = in.pos(F_SAT) && in.v[F_SAT];
        for (int i = 0; i < 4; i++)
          if (mask >> i & 1) t[reg][i] = sat ? fb(std::fmin(std::fmax(F(r[i]), 0.0f), 1.0f)) : r[i];
      }
      pc = next;
    }
    (void)res;
    return true;
  }
};
}  // namespace

Result simulate(const Compiled &c, const Env &env, const Result &shapes) {
  Machine mc(c, env);
  Result res;
  if (mc.setup() && mc.exec(res)) {
    res.killed = mc.killed;
    auto take = [&](const std::string &name, int reg, int comps, int cols) {
      Value v;
      auto sh = shapes.out.find(name);
      if (sh != shapes.out.end()) v.is_float = sh->second.is_float, v.rows = sh->second.rows;
      v.cols = cols, v.rows = comps;
      for (int col = 0; col < cols; col++)
        for (int i = 0; i < comps; i++) v.w.push_back(mc.t[reg + col][i]);
      res.out[name] = v;
    };
    if (!mc.killed) {
      if (c.frag) {
        if (c.color != NO_REG) take("color", c.color, 4, 1);
      } else {
        if (c.pos != NO_REG) take("gl_Position", c.pos, 4, 1);
        if (c.psize != NO_REG) take("gl_PointSize", c.psize, 1, 1);
        for (const Io &io : c.out) {
          auto sh = shapes.out.find(io.name);
          int n = sh == shapes.out.end() ? io.comps : (int)sh->second.w.size();
          int rows = n > 4 ? (n % 4 == 0 && n == 16 ? 4 : n == 9 ? 3 : n == 4 ? 2 : 4) : std::min(n, io.comps);
          int cols = n > 4 ? n / rows : 1;
          take(io.name, io.reg, rows, cols);
        }
      }
    }
  }
  res.error = mc.err;
  return res;
}

}  // namespace gc7000
