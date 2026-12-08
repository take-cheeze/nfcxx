// GLSL ES 1.00 and 3.00 sources rewritten as GLSL ES 3.10, the oldest ES version glslang turns into SPIR-V.
#pragma once
#include <string>

namespace gc7000 {

// ES 1.00: attribute/varying to in/out, gl_FragColor and gl_FragData to declared outputs, texture2D and its kin to
// texture and its kin, the #extension lines ES 3.10 has built in dropped. Both: identifiers that later versions
// took as keywords or built-in functions get a prefix. A source already at 3.10 or later, or desktop GLSL, is
// returned as it is. False and `err` for any other #version.
bool to_es310(const std::string &src, bool fragment, std::string &out, std::string &err);

}  // namespace gc7000
