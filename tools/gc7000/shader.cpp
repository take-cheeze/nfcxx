// shader.hpp: the compiled-shader record, its text form, test inputs, the texture function and the comparison.
#include "shader.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "spirv.hpp"

namespace gc7000 {

bool read_index(const std::string &path, std::vector<Compiled> &out, std::string &err) {
  std::ifstream f(path);
  if (!f) return err = "cannot read " + path, false;
  std::string line;
  Compiled *c = nullptr;
  int ln = 0;
  while (std::getline(f, line)) {
    ln++;
    std::istringstream is(line);
    std::string tag;
    is >> tag;
    if (tag == "blob") {
      out.emplace_back();
      c = &out.back();
      std::string stage;
      is >> c->name >> stage >> c->key >> c->temps >> c->sha;
      c->frag = stage == "frag";
      continue;
    }
    if (!c) return err = path + ":" + std::to_string(ln) + ": not in a block", false;
    if (tag == "code") {
      std::string h;
      while (is >> h) c->code.push_back((uint32_t)strtoul(h.c_str(), nullptr, 16));
    } else if (tag == "in" || tag == "out") {
      Io io;
      is >> io.reg >> io.slot >> io.comps >> io.interp >> io.name;
      (tag == "in" ? c->in : c->out).push_back(io);
    } else if (tag == "regs") {
      is >> c->pos >> c->psize >> c->id >> c->color >> c->depth;
    } else if (tag == "const") {
      ConstDword d;
      std::string h;
      is >> d.kind >> h;
      d.data = (uint32_t)strtoul(h.c_str(), nullptr, 16);
      c->consts.push_back(d);
    } else if (tag == "uniform") {
      Uniform u;
      std::string t;
      is >> u.name >> u.off >> u.dwords >> t >> u.array_len >> u.binding;
      u.gl_type = (uint32_t)strtoul(t.c_str(), nullptr, 16);
      c->uniforms.push_back(u);
    } else if (tag == "end") {
      c = nullptr;
    } else {
      return err = path + ":" + std::to_string(ln) + ": unknown line '" + tag + "'", false;
    }
  }
  return true;
}

std::string write(const Compiled &c) {
  std::string s;
  char b[128];
  snprintf(b, sizeof b, "blob %s %s %d %d %s\ncode", c.name.c_str(), c.frag ? "frag" : "vert", c.key, c.temps,
           c.sha.empty() ? "-" : c.sha.c_str());
  s += b;
  for (uint32_t w : c.code) snprintf(b, sizeof b, " %08x", w), s += b;
  s += "\n";
  for (int k = 0; k < 2; k++)
    for (const Io &io : k ? c.out : c.in)
      snprintf(b, sizeof b, "%s %d %d %d %d %s\n", k ? "out" : "in", io.reg, io.slot, io.comps, io.interp,
               io.name.c_str()), s += b;
  snprintf(b, sizeof b, "regs %d %d %d %d %d\n", c.pos, c.psize, c.id, c.color, c.depth), s += b;
  for (const ConstDword &d : c.consts) snprintf(b, sizeof b, "const %d %08x\n", d.kind, d.data), s += b;
  for (const Uniform &u : c.uniforms)
    snprintf(b, sizeof b, "uniform %s %u %u 0x%x %u %u\n", u.name.c_str(), u.off, u.dwords, u.gl_type, u.array_len,
             u.binding), s += b;
  return s + "end\n";
}

bool is_sampler(uint32_t t) {
  switch (t) {
  case 0x8b5d: case 0x8b5e: case 0x8b5f: case 0x8b60: case 0x8b62: case 0x8dc1: case 0x8dc4: case 0x8dc5:
  case 0x8dca: case 0x8dcb: case 0x8dcc: case 0x8dcf: case 0x8dd2: case 0x8dd3: case 0x8dd4: case 0x8dd7:
    return true;
  default:
    return false;
  }
}

int gl_type_scalars(uint32_t t) {
  switch (t) {
  case 0x1406: case 0x1404: case 0x1405: case 0x8b56: return 1;  // float int uint bool
  case 0x8b50: case 0x8b53: case 0x8b57: case 0x8dc6: return 2;  // vec2 ivec2 bvec2 uvec2
  case 0x8b51: case 0x8b54: case 0x8b58: case 0x8dc7: return 3;
  case 0x8b52: case 0x8b55: case 0x8b59: case 0x8dc8: return 4;
  case 0x8b5a: return 4;   // mat2
  case 0x8b5b: return 9;   // mat3
  case 0x8b5c: return 16;  // mat4
  default: return 0;
  }
}

static uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
static float bitsf(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

// A smooth function of the coordinate, different per sampler: what any texture of the run returns. The level of
// detail plays no part, so the plain, biased and explicit-level forms of one look-up agree.
void texel(const std::string &sampler, const float c[4], int dims, float out[4]) {
  uint32_t h = 2166136261u;
  for (char ch : sampler) h = (h ^ (uint8_t)ch) * 16777619u;
  float k = (float)(h % 1000) / 1000.0f;
  float x = c[0], y = dims > 1 ? c[1] : 0, z = dims > 2 ? c[2] : 0;
  out[0] = 0.5f + 0.5f * std::sin(3.0f * x + 1.7f * y + k);
  out[1] = 0.5f + 0.5f * std::cos(2.0f * y - 1.3f * z + 2 * k);
  out[2] = std::fmod(std::fabs(x * y + z + k), 1.0f);
  out[3] = 0.25f + 0.5f * k;
}

namespace {
struct Rng {
  uint64_t s;
  uint32_t next() {
    s = s * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(s >> 33);
  }
  float uniform(float lo, float hi) { return lo + (hi - lo) * (next() & 0xffffff) / (float)0x1000000; }
};
}  // namespace

static Value random_value(const spv::Module &m, uint32_t type, Rng &r) {
  Value v;
  const spv::Type &t = m.type(type);
  uint32_t cols = 1, rows = 1;
  if (t.k == spv::T_MAT) cols = t.count, rows = m.components(t.elem);
  else if (t.k == spv::T_ARR) cols = t.count, rows = m.scalars(t.elem);
  else rows = m.scalars(type);
  v.cols = (int)cols, v.rows = (int)rows;
  spv::TK k = m.scalar_kind(type);
  v.is_float = k == spv::T_FLOAT;
  uint32_t n = m.scalars(type);
  for (uint32_t i = 0; i < n; i++) {
    if (k == spv::T_FLOAT) v.w.push_back(fbits(r.uniform(-2.0f, 2.0f)));
    else if (k == spv::T_BOOL) v.w.push_back(r.next() & 1);
    else v.w.push_back((uint32_t)((int)(r.next() % 17) - (m.is_signed(type) ? 8 : 0)));
  }
  return v;
}

// a uniform's leaves: "name" for a scalar, vector, matrix or array of them; "name.member" through structs
static void add_uniform_leaves(const spv::Module &m, uint32_t type, const std::string &name, Env &e, Rng &r,
                               uint32_t struct_id = 0) {
  const spv::Type &t = m.type(type);
  if (t.k == spv::T_STRUCT) {
    for (size_t i = 0; i < t.members.size(); i++) {
      auto n = m.member_names.find((uint64_t)type << 32 | i);
      std::string mn = n == m.member_names.end() ? std::to_string(i) : n->second;
      add_uniform_leaves(m, t.members[i], name.empty() ? mn : name + "." + mn, e, r, type);
    }
    return;
  }
  (void)struct_id;
  if (t.k == spv::T_SAMPLED || t.k == spv::T_IMAGE) return;
  if (t.k == spv::T_ARR && m.type(t.elem).k == spv::T_STRUCT) {
    for (uint32_t i = 0; i < t.count; i++) add_uniform_leaves(m, t.elem, name + "[" + std::to_string(i) + "]", e, r);
    return;
  }
  e.uniforms[name] = random_value(m, type, r);
}

Env make_env(const spv::Module &m, uint32_t seed) {
  Env e;
  Rng r{seed * 2654435761ull + 12345};
  for (uint32_t id : m.var_order) {
    const spv::Var &v = m.vars.at(id);
    if (v.storage == spv::SInput && v.builtin < 0 && !v.name.empty()) e.inputs[v.name] = random_value(m, v.type, r);
    if (v.storage == spv::SUniformConstant || v.storage == spv::SUniform || v.storage == spv::SPushConstant) {
      // a block's members are named without the block's instance name (ES default uniforms have none)
      bool block = m.type(v.type).k == spv::T_STRUCT && v.storage != spv::SUniformConstant;
      add_uniform_leaves(m, v.type, block ? "" : v.name, e, r);
    }
  }
  e.frag_coord[0] = (float)(r.next() % 256) + 0.5f;
  e.frag_coord[1] = (float)(r.next() % 256) + 0.5f;
  e.frag_coord[2] = r.uniform(0, 1);
  e.frag_coord[3] = r.uniform(0.5f, 2.0f);
  e.front_facing = r.next() & 1;
  e.point_coord[0] = r.uniform(0, 1);
  e.point_coord[1] = r.uniform(0, 1);
  e.vertex_id = r.next() % 1000;
  e.instance_id = r.next() % 16;
  return e;
}

static bool close_enough(float a, float b) {
  if (std::isnan(a) || std::isnan(b)) return std::isnan(a) && std::isnan(b);
  if (std::isinf(a) || std::isinf(b)) return a == b;
  float d = std::fabs(a - b);
  return d <= 1e-4f || d <= 1e-3f * std::fmax(std::fabs(a), std::fabs(b));
}

bool same(const Result &want, const Result &got, std::string &why) {
  char b[256];
  if (!want.error.empty()) return why = "reference: " + want.error, false;
  if (!got.error.empty()) return why = got.error, false;
  if (want.killed != got.killed) return why = want.killed ? "not discarded" : "discarded", false;
  if (want.killed) return true;
  for (auto &[name, wv] : want.out) {
    auto g = got.out.find(name);
    if (g == got.out.end()) continue;  // the other side has no such output: nothing to compare
    const Value &gv = g->second;
    size_t n = std::min(wv.w.size(), gv.w.size());
    for (size_t i = 0; i < n; i++) {
      bool ok = wv.is_float ? close_enough(bitsf(wv.w[i]), bitsf(gv.w[i])) : wv.w[i] == gv.w[i];
      if (!ok) {
        if (wv.is_float)
          snprintf(b, sizeof b, "%s[%zu]: %g, want %g", name.c_str(), i, bitsf(gv.w[i]), bitsf(wv.w[i]));
        else
          snprintf(b, sizeof b, "%s[%zu]: 0x%x, want 0x%x", name.c_str(), i, gv.w[i], wv.w[i]);
        return why = b, false;
      }
    }
  }
  return true;
}

}  // namespace gc7000
