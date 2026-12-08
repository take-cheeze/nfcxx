// What a GC7000 shader compiler hands over (the instruction words and yakogl's ShcViv wiring), the inputs a test
// run gives a shader, and what it gives back (docs/notes/gc7000.md, "Checking a compiler without a GPU").
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace gc7000 {

namespace spv {
struct Module;
}

constexpr int NO_REG = 255;

struct Io {
  int reg = 0, slot = 0, comps = 0, interp = 0;
  std::string name;
};
struct ConstDword {
  int kind = 0;  // yakogl's ShcVivConst: 0 unused, 1 literal, 2 uniform block dword, 3.. texture properties
  uint32_t data = 0;
};
struct Uniform {
  std::string name;
  uint32_t off = 0, dwords = 0, gl_type = 0, array_len = 1, binding = 0;
};

// One stage as compiled: Mesa's row of yakogl's table, or ours.
struct Compiled {
  std::string name, sha;
  bool frag = false;
  int key = 0, temps = 0;
  std::vector<uint32_t> code;
  std::vector<Io> in, out;
  int pos = NO_REG, psize = NO_REG, id = NO_REG, color = NO_REG, depth = NO_REG;
  std::vector<ConstDword> consts;
  std::vector<Uniform> uniforms;
  // what etna_shc's JSON says besides (etna.hpp): whether the shader can discard, each uniform leaf's vec4 slots
  // in Mesa's numbering, and each block dword of a constant-file entry as Mesa's uniform index (slot * 4 + lane)
  bool discard = false;
  struct MesaLeaf {
    std::string name;
    int slot = 0, vec4s = 0;
  };
  std::vector<MesaLeaf> mesa_leaves;
  std::map<uint32_t, uint32_t> mesa_index;
};

// The blocks of scripts/gc7000-yakogl-table.rb's index.txt; write() gives the same form.
bool read_index(const std::string &path, std::vector<Compiled> &out, std::string &err);
std::string write(const Compiled &c);
bool is_sampler(uint32_t gl_type);
int gl_type_scalars(uint32_t gl_type);  // the scalars of one element (mat3: 9), 0 for a sampler

// A value as a test run sees it: words, and the shape that places them in registers (columns of `rows`).
struct Value {
  int cols = 1, rows = 4;
  bool is_float = true;
  std::vector<uint32_t> w;  // cols * rows words, column after column
};

// The inputs of one run, keyed by GLSL name: attributes or varyings, and uniforms by leaf ("ubuf.mvp", "k" for
// the whole array k). Samplers are named by their uniform; a texel is a fixed function of the name and coordinate.
struct Env {
  std::map<std::string, Value> inputs, uniforms;
  float frag_coord[4] = {0, 0, 0, 1};
  float point_coord[2] = {0, 0};
  bool front_facing = true;
  uint32_t vertex_id = 0, instance_id = 0;
};
void texel(const std::string &sampler, const float coord[4], int dims, float out[4]);

// What a run gives back: outputs by name ("gl_Position", "gl_PointSize", a varying's name, "color" for the
// fragment colour), and whether the fragment was discarded.
struct Result {
  std::map<std::string, Value> out;
  bool killed = false;
  bool undefined = false;  // the reference met undefined behaviour (an integer division by zero): any output goes
  std::string error;  // a run that could not be made: what stopped it
};

// Random inputs for the module's inputs and uniforms (the shapes come from the SPIR-V types)
Env make_env(const spv::Module &m, uint32_t seed);

// Within tolerance on every component both sides have; `why` says the first difference.
bool same(const Result &want, const Result &got, std::string &why);

}  // namespace gc7000
