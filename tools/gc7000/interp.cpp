// The reference: the SPIR-V of a shader run directly on an Env (interp.hpp). Every value is its flattened 32-bit
// words; a pointer is a variable and a word offset into it.
#include "interp.hpp"

#include <cmath>
#include <cstring>
#include <functional>

#include "spirv.hpp"

namespace gc7000 {

using namespace spv;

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

namespace {
struct Ptr {
  uint32_t var = 0, off = 0, type = 0;
};

struct Run {
  const Module &m;
  const Env &env;
  std::map<uint32_t, std::vector<uint32_t>> mem;  // variable -> words
  std::map<uint32_t, std::vector<uint32_t>> val;  // SSA id -> words
  std::map<uint32_t, Ptr> ptr;                    // SSA id -> pointer
  std::map<uint32_t, uint32_t> sampler;           // SSA id -> the sampler variable it came from
  std::string err;
  bool killed = false, undefined = false;
  float dx[4] = {}, dy[4] = {};

  Run(const Module &mod, const Env &e) : m(mod), env(e) {}

  bool fail(const std::string &s) {
    if (err.empty()) err = s;
    return false;
  }
  const std::vector<uint32_t> &get(uint32_t id) {
    auto v = val.find(id);
    if (v != val.end()) return v->second;
    auto c = m.consts.find(id);
    if (c != m.consts.end()) return c->second;
    static const std::vector<uint32_t> none;
    fail("value %" + std::to_string(id) + " is not known");
    return none;
  }

  // the offset of member/element `idx` of `type`, and its type
  uint32_t offset_in(uint32_t type, uint32_t idx, uint32_t &elem) {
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

  void init_var(const Var &v) {
    std::vector<uint32_t> w(m.scalars(v.type), 0);
    std::function<void(uint32_t, uint32_t, const std::string &)> fill = [&](uint32_t type, uint32_t off,
                                                                           const std::string &name) {
      const Type &t = m.type(type);
      if (t.k == T_STRUCT) {
        for (size_t i = 0; i < t.members.size(); i++) {
          auto n = m.member_names.find((uint64_t)type << 32 | i);
          std::string mn = n == m.member_names.end() ? std::to_string(i) : n->second;
          uint32_t e;
          fill(t.members[i], off + offset_in(type, (uint32_t)i, e), name.empty() ? mn : name + "." + mn);
        }
        return;
      }
      if (t.k == T_ARR && m.type(t.elem).k == T_STRUCT) {
        for (uint32_t i = 0; i < t.count; i++)
          fill(t.elem, off + i * m.scalars(t.elem), name + "[" + std::to_string(i) + "]");
        return;
      }
      auto u = env.uniforms.find(name);
      if (u != env.uniforms.end())
        for (size_t i = 0; i < u->second.w.size() && off + i < w.size(); i++) w[off + i] = u->second.w[i];
    };
    if (v.storage == SUniformConstant || v.storage == SUniform || v.storage == SPushConstant) {
      bool block = m.type(v.type).k == T_STRUCT && v.storage != SUniformConstant;
      fill(v.type, 0, block ? "" : v.name);
    } else if (v.storage == SInput) {
      if (v.builtin == BFragCoord) {
        for (int i = 0; i < 4; i++) w[i] = fb(env.frag_coord[i]);
      } else if (v.builtin == BFrontFacing) {
        w[0] = env.front_facing;
      } else if (v.builtin == BVertexId || v.builtin == BVertexIndex) {
        w[0] = env.vertex_id;
      } else if (v.builtin == BInstanceId || v.builtin == BInstanceIndex) {
        w[0] = env.instance_id;
      } else if (v.builtin == BPointCoord) {
        w[0] = fb(env.point_coord[0]), w[1] = fb(env.point_coord[1]);
      } else if (v.builtin >= 0) {
        fail("built-in input " + std::to_string(v.builtin) + " is not modelled");
      } else {
        auto in = env.inputs.find(v.name);
        if (in != env.inputs.end()) w = in->second.w;
      }
    }
    mem[v.id] = w;
  }

  std::vector<uint32_t> load(const Ptr &p, uint32_t type) {
    std::vector<uint32_t> &w = mem[p.var];
    uint32_t n = m.scalars(type);
    if (p.off + n > w.size()) return fail("a load past its variable"), std::vector<uint32_t>(n);
    return std::vector<uint32_t>(w.begin() + p.off, w.begin() + p.off + n);
  }

  bool step(const Inst &in, uint32_t &next, uint32_t prev, bool &done);
  Result run();
};
}  // namespace

template <class F>
static std::vector<uint32_t> map1(const std::vector<uint32_t> &a, F f) {
  std::vector<uint32_t> r(a.size());
  for (size_t i = 0; i < a.size(); i++) r[i] = f(a[i]);
  return r;
}
template <class F>
static std::vector<uint32_t> map2(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b, F f) {
  std::vector<uint32_t> r(a.size());
  for (size_t i = 0; i < a.size(); i++) r[i] = f(a[i], b[b.size() == 1 ? 0 : i]);
  return r;
}

static float fmod_glsl(float x, float y) { return x - y * std::floor(x / y); }

bool Run::step(const Inst &in, uint32_t &next, uint32_t prev, bool &done) {
  auto A = [&](int i) -> const std::vector<uint32_t> & { return get(in.a[i]); };
  auto F = [](uint32_t u) { return bf(u); };
  auto set = [&](std::vector<uint32_t> v) { val[in.id] = std::move(v); };
  switch (in.op) {
  case OpVariable: return true;  // function variables were made with the module's
  case OpLoad: {
    auto p = ptr.find(in.a[0]);
    if (p == ptr.end()) return fail("load through an unknown pointer");
    const Type &t = m.type(in.type);
    if (t.k == T_SAMPLED || t.k == T_IMAGE) {
      sampler[in.id] = p->second.var;
      return true;
    }
    set(load(p->second, in.type));
    return true;
  }
  case OpStore: {
    auto p = ptr.find(in.a[0]);
    if (p == ptr.end()) return fail("store through an unknown pointer");
    const std::vector<uint32_t> &v = A(1);
    std::vector<uint32_t> &w = mem[p->second.var];
    for (size_t i = 0; i < v.size() && p->second.off + i < w.size(); i++) w[p->second.off + i] = v[i];
    return true;
  }
  case OpAccessChain: {
    auto p = ptr.find(in.a[0]);
    if (p == ptr.end()) return fail("an access chain of an unknown pointer");
    Ptr q = p->second;
    for (size_t i = 1; i < in.a.size(); i++) {
      const std::vector<uint32_t> &ix = A((int)i);
      uint32_t e;
      const Type &t = m.type(q.type);
      uint32_t idx = ix[0];
      if (t.k != T_STRUCT && t.count && idx >= t.count) idx = t.count - 1;  // out of range: clamp, as GLSL ES allows
      q.off += offset_in(q.type, idx, e);
      q.type = e;
    }
    ptr[in.id] = q;
    return true;
  }
  case OpCopyObject: set(A(0)); return true;
  case OpImage: case OpSampledImage: {
    auto s = sampler.find(in.a[0]);
    if (s == sampler.end()) return fail("an image of an unknown sampler");
    sampler[in.id] = s->second;
    return true;
  }
  case OpUndef: set(std::vector<uint32_t>(m.scalars(in.type), 0)); return true;
  case OpCompositeConstruct: {
    std::vector<uint32_t> r;
    for (size_t i = 0; i < in.a.size(); i++) {
      const std::vector<uint32_t> &v = A((int)i);
      r.insert(r.end(), v.begin(), v.end());
    }
    set(r);
    return true;
  }
  case OpCompositeExtract: {
    uint32_t type = 0, off = 0;
    // the type of operand 0 is not kept; walk from the result type backwards is not possible, so find it
    auto vt = [&](uint32_t id) -> uint32_t {
      for (auto &b : m.blocks)
        for (auto &i : b.body)
          if (i.id == id) return i.type;
      auto c = m.const_type.find(id);
      return c == m.const_type.end() ? 0 : c->second;
    };
    type = vt(in.a[0]);
    for (size_t i = 1; i < in.a.size(); i++) {
      uint32_t e;
      off += offset_in(type, in.a[i], e);
      type = e;
    }
    const std::vector<uint32_t> &v = A(0);
    uint32_t n = m.scalars(in.type);
    if (off + n > v.size()) return fail("extract past its composite");
    set(std::vector<uint32_t>(v.begin() + off, v.begin() + off + n));
    return true;
  }
  case OpCompositeInsert: {
    std::vector<uint32_t> r = A(1);
    uint32_t type = in.type, off = 0;
    for (size_t i = 2; i < in.a.size(); i++) {
      uint32_t e;
      off += offset_in(type, in.a[i], e);
      type = e;
    }
    const std::vector<uint32_t> &v = A(0);
    for (size_t i = 0; i < v.size() && off + i < r.size(); i++) r[off + i] = v[i];
    set(r);
    return true;
  }
  case OpVectorExtractDynamic: case OpVectorInsertDynamic: {
    // an index past the end reads or writes the last component, as access chains do here
    bool ins = in.op == OpVectorInsertDynamic;
    std::vector<uint32_t> v = A(0);
    size_t i = std::min((size_t)A(ins ? 2 : 1)[0], v.size() - 1);
    if (ins) v[i] = A(1)[0], set(v);
    else set({v[i]});
    return true;
  }
  case OpVectorShuffle: {
    const std::vector<uint32_t> &a = A(0), &b = A(1);
    std::vector<uint32_t> r;
    for (size_t i = 2; i < in.a.size(); i++) {
      uint32_t k = in.a[i];
      r.push_back(k < a.size() ? a[k] : k - a.size() < b.size() ? b[k - a.size()] : 0);
    }
    set(r);
    return true;
  }
  case OpFNegate: set(map1(A(0), [&](uint32_t x) { return fb(-F(x)); })); return true;
  case OpSNegate: set(map1(A(0), [&](uint32_t x) { return (uint32_t)-(int32_t)x; })); return true;
  case OpFAdd: set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return fb(F(x) + F(y)); })); return true;
  case OpFSub: set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return fb(F(x) - F(y)); })); return true;
  case OpFMul: case OpVectorTimesScalar: case OpMatrixTimesScalar:
    set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return fb(F(x) * F(y)); }));
    return true;
  case OpFDiv: set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return fb(F(x) / F(y)); })); return true;
  case OpFMod: set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return fb(fmod_glsl(F(x), F(y))); })); return true;
  case OpIAdd: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x + y; })); return true;
  case OpISub: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x - y; })); return true;
  case OpIMul: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x * y; })); return true;
  // a zero divisor is undefined (SPIR-V and GLSL): the run is not compared
  case OpUDiv: set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return y ? x / y : (undefined = true, 0u); })); return true;
  case OpUMod: set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return y ? x % y : (undefined = true, 0u); })); return true;
  case OpSDiv:
    set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) {
      return y ? (uint32_t)((int32_t)x / (int32_t)y) : (undefined = true, 0u);
    }));
    return true;
  case OpSRem: case OpSMod:  // SRem takes the dividend's sign, SMod the divisor's
    set(map2(A(0), A(1), [&, mod = in.op == OpSMod](uint32_t x, uint32_t y) {
      if (!y) return undefined = true, 0u;
      int32_t r = (int32_t)x % (int32_t)y;
      if (mod && r && (r < 0) != ((int32_t)y < 0)) r += (int32_t)y;
      return (uint32_t)r;
    }));
    return true;
  case OpBitwiseAnd: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x & y; })); return true;
  case OpBitwiseOr: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x | y; })); return true;
  case OpBitwiseXor: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x ^ y; })); return true;
  case OpNot: set(map1(A(0), [](uint32_t x) { return ~x; })); return true;
  case OpShiftLeftLogical: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x << (y & 31); })); return true;
  case OpShiftRightLogical: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return x >> (y & 31); })); return true;
  case OpShiftRightArithmetic:
    set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return (uint32_t)((int32_t)x >> (y & 31)); }));
    return true;
  case OpLogicalAnd: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return (uint32_t)(x && y); })); return true;
  case OpLogicalOr: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return (uint32_t)(x || y); })); return true;
  case OpLogicalEqual: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return (uint32_t)(!x == !y); })); return true;
  case OpLogicalNotEqual: set(map2(A(0), A(1), [](uint32_t x, uint32_t y) { return (uint32_t)(!x != !y); })); return true;
  case OpLogicalNot: set(map1(A(0), [](uint32_t x) { return (uint32_t)!x; })); return true;
  case OpAny: case OpAll: {
    bool r = in.op == OpAll;
    for (uint32_t x : A(0)) r = in.op == OpAll ? r && x : r || x;
    set({(uint32_t)r});
    return true;
  }
  case OpSelect: {
    const std::vector<uint32_t> &c = A(0), &a = A(1), &b = A(2);
    std::vector<uint32_t> r(a.size());
    for (size_t i = 0; i < a.size(); i++) r[i] = c[c.size() == 1 ? 0 : i] ? a[i] : b[i];
    set(r);
    return true;
  }
#define CMP(OPC, EXPR) \
  case OPC: set(map2(A(0), A(1), [&](uint32_t x, uint32_t y) { return (uint32_t)(EXPR); })); return true;
    CMP(OpIEqual, x == y)
    CMP(OpINotEqual, x != y)
    CMP(OpUGreaterThan, x > y)
    CMP(OpUGreaterThanEqual, x >= y)
    CMP(OpULessThan, x < y)
    CMP(OpULessThanEqual, x <= y)
    CMP(OpSGreaterThan, (int32_t)x > (int32_t)y)
    CMP(OpSGreaterThanEqual, (int32_t)x >= (int32_t)y)
    CMP(OpSLessThan, (int32_t)x < (int32_t)y)
    CMP(OpSLessThanEqual, (int32_t)x <= (int32_t)y)
    CMP(OpFOrdEqual, F(x) == F(y))
    CMP(OpFOrdNotEqual, F(x) != F(y) && !std::isnan(F(x)) && !std::isnan(F(y)))
    CMP(OpFUnordNotEqual, !(F(x) == F(y)))
    CMP(OpFOrdLessThan, F(x) < F(y))
    CMP(OpFOrdGreaterThan, F(x) > F(y))
    CMP(OpFOrdLessThanEqual, F(x) <= F(y))
    CMP(OpFOrdGreaterThanEqual, F(x) >= F(y))
#undef CMP
  case OpConvertFToS: set(map1(A(0), [&](uint32_t x) { return (uint32_t)(int32_t)F(x); })); return true;
  case OpConvertFToU: set(map1(A(0), [&](uint32_t x) { return F(x) <= 0 ? 0u : (uint32_t)F(x); })); return true;
  case OpConvertSToF: set(map1(A(0), [](uint32_t x) { return fb((float)(int32_t)x); })); return true;
  case OpConvertUToF: set(map1(A(0), [](uint32_t x) { return fb((float)x); })); return true;
  case OpBitcast: set(A(0)); return true;
  case OpDot: {
    float s = 0;
    const std::vector<uint32_t> &a = A(0), &b = A(1);
    for (size_t i = 0; i < a.size(); i++) s += F(a[i]) * F(b[i]);
    set({fb(s)});
    return true;
  }
  case OpMatrixTimesVector: {
    const std::vector<uint32_t> &mt = A(0), &v = A(1);
    uint32_t rows = m.scalars(in.type), cols = (uint32_t)v.size();
    std::vector<uint32_t> r(rows);
    for (uint32_t i = 0; i < rows; i++) {
      float s = 0;
      for (uint32_t c = 0; c < cols; c++) s += F(mt[c * rows + i]) * F(v[c]);
      r[i] = fb(s);
    }
    set(r);
    return true;
  }
  case OpVectorTimesMatrix: {
    const std::vector<uint32_t> &v = A(0), &mt = A(1);
    uint32_t rows = (uint32_t)v.size(), cols = m.scalars(in.type);
    std::vector<uint32_t> r(cols);
    for (uint32_t c = 0; c < cols; c++) {
      float s = 0;
      for (uint32_t i = 0; i < rows; i++) s += F(v[i]) * F(mt[c * rows + i]);
      r[c] = fb(s);
    }
    set(r);
    return true;
  }
  case OpMatrixTimesMatrix: {
    const std::vector<uint32_t> &a = A(0), &b = A(1);
    const Type &rt = m.type(in.type);
    uint32_t rows = m.components(rt.elem), cols = rt.count, inner = (uint32_t)(a.size() / rows);
    std::vector<uint32_t> r(rows * cols);
    for (uint32_t c = 0; c < cols; c++)
      for (uint32_t i = 0; i < rows; i++) {
        float s = 0;
        for (uint32_t k = 0; k < inner; k++) s += F(a[k * rows + i]) * F(b[c * inner + k]);
        r[c * rows + i] = fb(s);
      }
    set(r);
    return true;
  }
  case OpDPdx: case OpDPdy: case OpFwidth:
    return fail("derivatives are not modelled");
  case OpImageSampleImplicitLod: case OpImageSampleExplicitLod: case OpImageSampleProjImplicitLod:
  case OpImageSampleProjExplicitLod: {
    auto s = sampler.find(in.a[0]);
    if (s == sampler.end()) return fail("a sample of an unknown sampler");
    const Var &v = m.vars.at(s->second);
    const Type &st = m.type(v.type);
    int dims = 2;
    if (st.k == T_SAMPLED) {
      uint32_t d = m.type(st.elem).dim;
      dims = d == 0 ? 1 : d == 1 ? 2 : 3;
    }
    const std::vector<uint32_t> &c = A(1);
    float co[4] = {};
    for (size_t i = 0; i < c.size() && i < 4; i++) co[i] = F(c[i]);
    if (in.op == OpImageSampleProjImplicitLod || in.op == OpImageSampleProjExplicitLod) {
      float q = co[c.size() - 1];
      for (int i = 0; i < dims; i++) co[i] /= q;
    }
    float o[4];
    texel(v.name, co, dims, o);
    std::vector<uint32_t> r;
    for (int i = 0; i < 4; i++) r.push_back(fb(o[i]));
    set(r);
    return true;
  }
  case OpExtInst: {
    if (in.a[0] != m.glsl_ext) return fail("an extended instruction set other than GLSL.std.450");
    uint32_t g = in.a[1];
    auto X = [&](int i) -> const std::vector<uint32_t> & { return get(in.a[2 + i]); };
    auto f1 = [&](float (*f)(float)) { set(map1(X(0), [&](uint32_t x) { return fb(f(F(x))); })); return true; };
    auto f2 = [&](float (*f)(float, float)) {
      set(map2(X(0), X(1), [&](uint32_t x, uint32_t y) { return fb(f(F(x), F(y))); }));
      return true;
    };
    switch (g) {
    case GFAbs: return f1([](float x) { return std::fabs(x); });
    case GSAbs: set(map1(X(0), [](uint32_t x) { return (uint32_t)std::abs((int32_t)x); })); return true;
    case GFSign: return f1([](float x) { return x > 0 ? 1.0f : x < 0 ? -1.0f : 0.0f; });
    case GFloor: return f1([](float x) { return std::floor(x); });
    case GCeil: return f1([](float x) { return std::ceil(x); });
    case GTrunc: return f1([](float x) { return std::trunc(x); });
    case GFract: return f1([](float x) { return x - std::floor(x); });
    case GSin: return f1([](float x) { return std::sin(x); });
    case GCos: return f1([](float x) { return std::cos(x); });
    case GTan: return f1([](float x) { return std::tan(x); });
    case GAsin: return f1([](float x) { return std::asin(x); });
    case GAcos: return f1([](float x) { return std::acos(x); });
    case GAtan: return f1([](float x) { return std::atan(x); });
    case GAtan2: return f2([](float y, float x) { return std::atan2(y, x); });
    case GPow: return f2([](float x, float y) { return std::pow(x, y); });
    case GExp: return f1([](float x) { return std::exp(x); });
    case GLog: return f1([](float x) { return std::log(x); });
    case GExp2: return f1([](float x) { return std::exp2(x); });
    case GLog2: return f1([](float x) { return std::log2(x); });
    case GSqrt: return f1([](float x) { return std::sqrt(x); });
    case GInverseSqrt: return f1([](float x) { return 1.0f / std::sqrt(x); });
    case GFMin: return f2([](float x, float y) { return y < x ? y : x; });
    case GFMax: return f2([](float x, float y) { return x < y ? y : x; });
    case GSMin: set(map2(X(0), X(1), [](uint32_t x, uint32_t y) { return (int32_t)y < (int32_t)x ? y : x; })); return true;
    case GSMax: set(map2(X(0), X(1), [](uint32_t x, uint32_t y) { return (int32_t)x < (int32_t)y ? y : x; })); return true;
    case GUMin: set(map2(X(0), X(1), [](uint32_t x, uint32_t y) { return y < x ? y : x; })); return true;
    case GUMax: set(map2(X(0), X(1), [](uint32_t x, uint32_t y) { return x < y ? y : x; })); return true;
    case GFClamp: {
      const std::vector<uint32_t> &x = X(0), &lo = X(1), &hi = X(2);
      std::vector<uint32_t> r(x.size());
      for (size_t i = 0; i < x.size(); i++) {
        float v = F(x[i]), l = F(lo[lo.size() == 1 ? 0 : i]), h = F(hi[hi.size() == 1 ? 0 : i]);
        r[i] = fb(std::fmin(std::fmax(v, l), h));
      }
      set(r);
      return true;
    }
    case GFMix: {
      const std::vector<uint32_t> &x = X(0), &y = X(1), &a = X(2);
      std::vector<uint32_t> r(x.size());
      for (size_t i = 0; i < x.size(); i++) {
        float t = F(a[a.size() == 1 ? 0 : i]);
        r[i] = fb(F(x[i]) * (1 - t) + F(y[i]) * t);
      }
      set(r);
      return true;
    }
    case GStep: return f2([](float e, float x) { return x < e ? 0.0f : 1.0f; });
    case GSmoothStep: {
      const std::vector<uint32_t> &e0 = X(0), &e1 = X(1), &x = X(2);
      std::vector<uint32_t> r(x.size());
      for (size_t i = 0; i < x.size(); i++) {
        float a = F(e0[e0.size() == 1 ? 0 : i]), b = F(e1[e1.size() == 1 ? 0 : i]);
        float t = std::fmin(std::fmax((F(x[i]) - a) / (b - a), 0.0f), 1.0f);
        r[i] = fb(t * t * (3 - 2 * t));
      }
      set(r);
      return true;
    }
    case GFma: {
      const std::vector<uint32_t> &a = X(0), &b = X(1), &c = X(2);
      std::vector<uint32_t> r(a.size());
      for (size_t i = 0; i < a.size(); i++) r[i] = fb(F(a[i]) * F(b[i]) + F(c[i]));
      set(r);
      return true;
    }
    case GLength: case GNormalize: case GDistance: {
      std::vector<uint32_t> x = X(0);
      if (g == GDistance)
        for (size_t i = 0; i < x.size(); i++) x[i] = fb(F(x[i]) - F(X(1)[i]));
      float s = 0;
      for (uint32_t w : x) s += F(w) * F(w);
      if (g != GNormalize) set({fb(std::sqrt(s))});
      else set(map1(x, [&](uint32_t w) { return fb(F(w) / std::sqrt(s)); }));
      return true;
    }
    case GCross: {
      const std::vector<uint32_t> &a = X(0), &b = X(1);
      set({fb(F(a[1]) * F(b[2]) - F(a[2]) * F(b[1])), fb(F(a[2]) * F(b[0]) - F(a[0]) * F(b[2])),
           fb(F(a[0]) * F(b[1]) - F(a[1]) * F(b[0]))});
      return true;
    }
    default:
      return fail("GLSL.std.450 instruction " + std::to_string(g) + " is not modelled");
    }
  }
  case OpPhi:
    for (size_t i = 0; i + 1 < in.a.size(); i += 2)
      if (in.a[i + 1] == prev) {
        set(get(in.a[i]));
        return true;
      }
    return fail("a phi without the block it came from");
  case OpSelectionMerge: case OpLoopMerge: return true;
  case OpBranch: next = in.a[0]; return true;
  case OpBranchConditional: next = A(0)[0] ? in.a[1] : in.a[2]; return true;
  case OpSwitch: {
    uint32_t sel = A(0)[0];
    next = in.a[1];
    for (size_t i = 2; i + 1 < in.a.size(); i += 2)
      if (in.a[i] == sel) next = in.a[i + 1];
    return true;
  }
  case OpKill: killed = true, done = true; return true;
  case OpReturn: done = true; return true;
  default:
    return fail("SPIR-V instruction " + std::to_string(in.op) + " is not modelled");
  }
}

Result Run::run() {
  Result r;
  for (uint32_t id : m.var_order) {
    const Var &v = m.vars.at(id);
    init_var(v);
    ptr[id] = Ptr{id, 0, v.type};
  }
  std::map<uint32_t, size_t> block_at;
  for (size_t i = 0; i < m.blocks.size(); i++) block_at[m.blocks[i].label] = i;
  size_t b = 0;
  uint32_t prev = 0;
  bool done = false;
  for (long steps = 0; !done && err.empty(); steps++) {
    if (steps > 200000) {
      fail("did not finish in 200000 steps");
      break;
    }
    uint32_t next = 0;
    for (const Inst &in : m.blocks[b].body) {
      if (!step(in, next, prev, done) || done || next) break;
    }
    if (done || !err.empty()) break;
    if (!next) {
      fail("a block without a terminator");
      break;
    }
    prev = m.blocks[b].label;
    auto it = block_at.find(next);
    if (it == block_at.end()) {
      fail("a branch to an unknown block");
      break;
    }
    b = it->second;
  }
  r.error = err;
  r.killed = killed;
  r.undefined = undefined;
  if (!err.empty() || killed) return r;
  // outputs
  for (uint32_t id : m.var_order) {
    const Var &v = m.vars.at(id);
    if (v.storage != SOutput) continue;
    const std::vector<uint32_t> &w = mem[id];
    const Type &t = m.type(v.type);
    auto put = [&](const std::string &name, uint32_t type, uint32_t off) {
      Value val;
      uint32_t n = m.scalars(type);
      val.is_float = m.scalar_kind(type) == T_FLOAT;
      val.w.assign(w.begin() + off, w.begin() + off + n);
      r.out[name] = val;
    };
    if (t.k == T_STRUCT) {  // gl_PerVertex
      uint32_t off = 0;
      for (size_t i = 0; i < t.members.size(); i++) {
        auto bi = m.member_builtin.find((uint64_t)v.type << 32 | i);
        if (bi != m.member_builtin.end() && bi->second == BPosition) put("gl_Position", t.members[i], off);
        if (bi != m.member_builtin.end() && bi->second == BPointSize) put("gl_PointSize", t.members[i], off);
        off += m.scalars(t.members[i]);
      }
    } else if (v.builtin == BPosition) {
      put("gl_Position", v.type, 0);
    } else if (v.builtin == BFragDepth) {
      put("gl_FragDepth", v.type, 0);
    } else if (m.model == 4) {
      if (v.location <= 0) {
        uint32_t type = t.k == T_ARR ? t.elem : v.type;  // gl_FragData[0]
        put("color", type, 0);
      }
    } else {
      put(v.name, v.type, 0);
    }
  }
  return r;
}

Result interpret(const spv::Module &m, const Env &env) {
  Run r(m, env);
  return r.run();
}

}  // namespace gc7000
