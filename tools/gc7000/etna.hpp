// gc7000 etna-shc: the command line and JSON of yakogl's etna_shc (tools/vivante/etna_shc.c), so that yakogl's
// tools/vivante/gen_shader_table.py can build its GC7000 table from this compiler (docs/notes/gc7000.md, "Output
// for yakogl's table").
#pragma once
#include <cstdint>
#include <string>

#include "shader.hpp"

namespace gc7000 {

// Mesa's VS_LOAD_BALANCING word for the GC7000UL (vertex output buffer 1024, vertex cache 16, two shader cores),
// as yakogl's src/shaderc/online/abi.rs transcribes it; `varyings` counts the outputs besides the position.
uint32_t vs_load_balancing(int varyings);
// The most temporaries a vertex shader with this many varyings has been seen to run with on the board: above
// it the GPU has hung (yakogl's abi.rs, measured on vertex shaders).
int measured_safe_temps(int varyings);
std::string etna_json(const Compiled &c);

// gc7000 etna-shc vert|frag in.spv [model rev product [eco customer]]
int cmd_etna_shc(int argc, char **argv);

}  // namespace gc7000
