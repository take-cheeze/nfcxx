// etna_shc's command line and JSON (etna.hpp).
#include "etna.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

#include "codegen.hpp"
#include "isa.hpp"
#include "pipeline.hpp"
#include "spirv.hpp"

namespace gc7000 {

uint32_t vs_load_balancing(int varyings) {
  const uint32_t buffer = 1024, cache = 16, cores = 2;
  uint32_t half_out = (uint32_t)varyings / 2 + 1;  // the +1 is the position
  uint32_t b = (20480 / (buffer - 2 * half_out * cache) + 9) / 10;
  uint32_t a = (b + 256 / (cores * half_out)) / 2;
  return std::min(a, 255u) | std::min(b, 255u) << 8 | 0x3fu << 16 | 0x0fu << 24;
}

int measured_safe_temps(int varyings) {
  switch (varyings) {
  case 0: case 1: return 21;
  case 2: case 3: return 26;
  case 9: return 18;
  default: return 16;
  }
}

static std::string top_name(const std::string &n) {
  size_t k = n.find_first_of(".[");
  return k == std::string::npos ? n : n.substr(0, k);
}

std::string etna_json(const Compiled &c) {
  std::string s;
  char b[256];
  auto add = [&](const char *fmt, auto... args) {
    snprintf(b, sizeof b, fmt, args...);
    s += b;
  };
  int varyings = (int)c.out.size();
  int num_in = (int)c.in.size();
  add("{\n  \"stage\": \"%s\",\n", c.frag ? "frag" : "vert");
  s += "  \"compiler\": \"nfcxx gc7000\",\n";
  add("  \"code_size\": %zu,\n  \"num_temps\": %d,\n", c.code.size(), c.temps);
  add("  \"vs_pos_out_reg\": %d,\n  \"vs_pointsize_out_reg\": %d,\n  \"vs_id_in_reg\": %d,\n", c.frag ? -1 : c.pos,
      c.frag ? -1 : c.psize, c.frag ? -1 : c.id);
  add("  \"ps_color_out_reg\": %d,\n  \"ps_depth_out_reg\": %d,\n  \"input_count_unk8\": %d,\n",
      c.frag ? c.color : -1, c.frag ? c.depth : -1, c.frag ? 31 : (num_in + 4 + 15) / 16);
  add("  \"uses_discard\": %s,\n  \"vs_load_balancing\": \"0x%08x\",\n", c.discard ? "true" : "false",
      c.frag ? 0u : vs_load_balancing(varyings));
  s += "  \"inputs\": [";
  for (size_t i = 0; i < c.in.size(); i++)
    add("%s{ \"reg\": %d, \"slot\": %d, \"components\": %d, \"interp\": %d }", i ? ", " : "", c.in[i].reg,
        c.in[i].slot, c.in[i].comps, c.in[i].interp);
  s += "],\n  \"outputs\": [";
  for (size_t i = 0; i < c.out.size(); i++)
    add("%s{ \"reg\": %d, \"slot\": %d, \"components\": %d }", i ? ", " : "", c.out[i].reg, c.out[i].slot,
        c.out[i].comps);
  s += "],\n  \"uniforms\": [";
  for (size_t i = 0; i < c.consts.size(); i++) {
    uint32_t data = c.consts[i].data;
    if (c.consts[i].kind == 2) data = c.mesa_index.at(data);
    add("%s{ \"contents\": %d, \"data\": \"0x%08x\" }", i ? ", " : "", c.consts[i].kind, data);
  }
  s += "],\n  \"uniform_names\": [";
  // a uniform variable (a block's member) with its first vec4 slot and its count, then the samplers
  std::vector<std::pair<std::string, std::pair<int, int>>> tops;
  for (const Compiled::MesaLeaf &l : c.mesa_leaves) {
    std::string t = top_name(l.name);
    if (tops.empty() || tops.back().first != t) tops.push_back({t, {l.slot, 0}});
    tops.back().second.second += l.vec4s;
  }
  int n = 0;
  for (auto &[name, sv] : tops)
    add("%s{ \"name\": \"%s\", \"location\": %d, \"slot\": %d, \"vec4s\": %d }", n++ ? ", " : "", name.c_str(),
        sv.first, sv.first, sv.second);
  for (const Uniform &u : c.uniforms)
    if (is_sampler(u.gl_type))
      add("%s{ \"name\": \"%s\", \"location\": %u, \"unit\": %u, \"vec4s\": 0 }", n++ ? ", " : "", u.name.c_str(),
          u.binding, u.binding);
  s += "],\n  \"code\": [";
  for (size_t i = 0; i < c.code.size(); i++) add("%s\"0x%08x\"", i ? ", " : "", c.code[i]);
  s += "]\n}\n";
  return s;
}

int cmd_etna_shc(int argc, char **argv) {
  if (argc != 2 && argc != 5 && argc != 7)
    return fprintf(stderr, "usage: gc7000 etna-shc vert|frag in.spv [model rev productid [ecoid customerid]]\n"), 2;
  if (argc > 2 && strtoul(argv[2], nullptr, 0) != 0x7000)
    return fprintf(stderr, "gc7000: only the GC7000 (model 0x7000) is targeted, not %s\n", argv[2]), 1;
  bool frag = !strcmp(argv[0], "frag");
  std::ifstream f(argv[1], std::ios::binary);
  if (!f) return fprintf(stderr, "gc7000: cannot read %s\n", argv[1]), 1;
  std::stringstream ss;
  ss << f.rdbuf();
  std::string bytes = ss.str();
  std::vector<uint32_t> in(bytes.size() / 4), words;
  memcpy(in.data(), bytes.data(), in.size() * 4);
  std::string err;
  spv::Module m;
  if (!optimize_spirv(in, words, err) || !spv::read(words, m, err)) return fprintf(stderr, "gc7000: %s\n", err.c_str()), 1;
  Compiled c;
  if (!compile(m, frag, c, err)) return fprintf(stderr, "gc7000: not compiled: %s\n", err.c_str()), 1;
  // the board hangs above this (yakogl's abi.rs): refused rather than handed over
  if (!frag && c.temps > measured_safe_temps((int)c.out.size()))
    return fprintf(stderr, "gc7000: not compiled: %d temporaries, above the %d measured safe with %zu varyings\n",
                   c.temps, measured_safe_temps((int)c.out.size()), c.out.size()), 1;
  fputs(etna_json(c).c_str(), stdout);
  for (size_t i = 0; i + 3 < c.code.size(); i += 4) {  // the disassembly after the JSON, as etna_shc prints it
    Inst ins;
    if (!decode(from_dwords(&c.code[i]), ins)) printf("%3zu: %s\n", i / 4, disasm(ins).c_str());
  }
  return 0;
}

}  // namespace gc7000
