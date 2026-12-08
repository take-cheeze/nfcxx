// GLSL ES 1.00 and 3.00 to ES 3.10, so glslang can make SPIR-V of them (glsl.hpp, docs/notes/gc7000.md).
#include "glsl.hpp"

#include <cctype>
#include <cstdlib>
#include <map>
#include <set>

namespace gc7000 {

// Names an ES 1.00 or 3.00 shader may use for its own identifiers that ES 3.10 takes: keywords and reserved words
// added since, and built-in functions added since (a shader's own function of that name would redefine a
// built-in). Renamed with a prefix before anything else is rewritten.
static const std::set<std::string> &taken_since(int version) {
  static const std::set<std::string> from100 = {
    // ES 3.00 keywords and reserved words
    "layout", "centroid", "flat", "smooth", "case", "default", "switch", "uint", "uvec2", "uvec3", "uvec4",
    "sampler3D", "sampler2DShadow", "samplerCubeShadow", "sampler2DArray", "sampler2DArrayShadow", "isampler2D",
    "isampler3D", "isamplerCube", "isampler2DArray", "usampler2D", "usampler3D", "usamplerCube", "usampler2DArray",
    "mat2x2", "mat2x3", "mat2x4", "mat3x2", "mat3x3", "mat3x4", "mat4x2", "mat4x3", "mat4x4", "noperspective",
    "patch", "sample", "resource", "subroutine", "common", "partition", "active", "filter", "superp", "image1D",
    "image2D", "image3D", "imageCube", "iimage1D", "iimage2D", "iimage3D", "iimageCube", "uimage1D", "uimage2D",
    "uimage3D", "uimageCube", "image1DArray", "image2DArray", "iimage1DArray", "iimage2DArray", "uimage1DArray",
    "uimage2DArray", "image1DShadow", "image2DShadow", "image1DArrayShadow", "image2DArrayShadow", "imageBuffer",
    "iimageBuffer", "uimageBuffer", "sampler1DArray", "sampler1DArrayShadow", "isampler1D", "isampler1DArray",
    "usampler1D", "usampler1DArray", "isampler2DRect", "usampler2DRect", "samplerBuffer", "isamplerBuffer",
    "usamplerBuffer", "sampler2DMS", "isampler2DMS", "usampler2DMS", "sampler2DMSArray", "isampler2DMSArray",
    "usampler2DMSArray", "trunc", "round", "roundEven", "modf", "isnan", "isinf", "sinh", "cosh", "tanh", "asinh",
    "acosh", "atanh", "floatBitsToInt", "floatBitsToUint", "intBitsToFloat", "uintBitsToFloat", "packSnorm2x16",
    "unpackSnorm2x16", "packUnorm2x16", "unpackUnorm2x16", "packHalf2x16", "unpackHalf2x16", "outerProduct",
    "transpose", "determinant", "inverse", "texture", "textureProj", "textureLod", "textureOffset", "texelFetch",
    "texelFetchOffset", "textureProjOffset", "textureLodOffset", "textureProjLod", "textureProjLodOffset",
    "textureGrad", "textureGradOffset", "textureProjGrad", "textureProjGradOffset", "textureSize",
  };
  static const std::set<std::string> from300 = {
    // ES 3.10 keywords
    "buffer", "shared", "coherent", "volatile", "restrict", "readonly", "writeonly", "atomic_uint", "imageCubeArray",
    "iimageCubeArray", "uimageCubeArray", "samplerCubeArray", "samplerCubeArrayShadow", "isamplerCubeArray",
    "usamplerCubeArray", "packSnorm4x8", "unpackSnorm4x8", "packUnorm4x8", "unpackUnorm4x8", "bitfieldExtract",
    "bitfieldInsert", "bitfieldReverse", "bitCount", "findLSB", "findMSB", "uaddCarry", "usubBorrow", "umulExtended",
    "imulExtended", "frexp", "ldexp", "textureGather", "textureGatherOffset", "imageSize", "imageLoad", "imageStore",
    "memoryBarrier", "barrier",
  };
  static std::set<std::string> v100, v300;
  if (v100.empty()) {
    v100 = from100;
    v100.insert(from300.begin(), from300.end());
    v300 = from300;
  }
  return version == 100 ? v100 : v300;
}

// ES 1.00's texture functions, and the extension forms, as ES 3.00 names them
static const std::map<std::string, std::string> TEXFN = {
  {"texture2D", "texture"},
  {"texture2DProj", "textureProj"},
  {"texture2DLod", "textureLod"},
  {"texture2DLodEXT", "textureLod"},
  {"texture2DProjLod", "textureProjLod"},
  {"texture2DProjLodEXT", "textureProjLod"},
  {"texture2DGradEXT", "textureGrad"},
  {"texture2DProjGradEXT", "textureProjGrad"},
  {"textureCube", "texture"},
  {"textureCubeLod", "textureLod"},
  {"textureCubeLodEXT", "textureLod"},
  {"textureCubeGradEXT", "textureGrad"},
};

static bool ident_start(char c) { return isalpha((unsigned char)c) || c == '_'; }
static bool ident_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

// Each identifier of the text outside comments through `f`; comments and everything else verbatim.
template <class F>
static std::string map_idents(const std::string &s, F f) {
  std::string r;
  size_t i = 0;
  while (i < s.size()) {
    if (s.compare(i, 2, "//") == 0) {
      size_t e = s.find('\n', i);
      e = e == std::string::npos ? s.size() : e;
      r.append(s, i, e - i), i = e;
    } else if (s.compare(i, 2, "/*") == 0) {
      size_t e = s.find("*/", i + 2);
      e = e == std::string::npos ? s.size() : e + 2;
      r.append(s, i, e - i), i = e;
    } else if (ident_start(s[i]) && (i == 0 || !(ident_char(s[i - 1]) || s[i - 1] == '.'))) {
      size_t e = i;
      while (e < s.size() && ident_char(s[e])) e++;
      r += f(s.substr(i, e - i));
      i = e;
    } else {
      r += s[i++];
    }
  }
  return r;
}

// The first line that is a directive, skipping blank lines and comments: its text, and where it starts and ends
static bool find_version(const std::string &s, int &version, bool &es, size_t &b, size_t &e) {
  size_t i = 0;
  for (;;) {
    while (i < s.size() && isspace((unsigned char)s[i])) i++;
    if (s.compare(i, 2, "//") == 0) {
      i = s.find('\n', i);
      if (i == std::string::npos) return false;
    } else if (s.compare(i, 2, "/*") == 0) {
      i = s.find("*/", i);
      if (i == std::string::npos) return false;
      i += 2;
    } else {
      break;
    }
  }
  if (s.compare(i, 8, "#version") != 0) return false;
  b = i;
  e = s.find('\n', i);
  if (e == std::string::npos) e = s.size();
  std::string line = s.substr(b, e - b);
  version = atoi(line.c_str() + 8);
  es = line.find(" es") != std::string::npos;
  return true;
}

bool to_es310(const std::string &src, bool fragment, std::string &out, std::string &err) {
  int version = 100;
  bool es = true;
  size_t vb = 0, ve = 0;
  bool has_version = find_version(src, version, es, vb, ve);
  std::string body = src;
  if (has_version) body.replace(vb, ve - vb, "");  // keep the line count of what follows the line
  if (has_version && version >= 310) {
    out = src;  // already a version glslang takes to SPIR-V (desktop 450, or ES 3.10 and later)
    return true;
  }
  if (!(version == 100 || (version == 300 && es))) {
    err = "#version " + std::to_string(version) + (es ? " es" : "") + " is not GLSL ES 1.00 or 3.00";
    return false;
  }
  // #extension lines of what ES 3.10 has built in
  std::string kept;
  size_t i = 0;
  while (i < body.size()) {
    size_t e = body.find('\n', i);
    e = e == std::string::npos ? body.size() : e + 1;
    std::string line = body.substr(i, e - i);
    size_t a = line.find_first_not_of(" \t");
    if (a != std::string::npos && line.compare(a, 10, "#extension") == 0 &&
        (line.find("GL_OES_standard_derivatives") != std::string::npos ||
         line.find("GL_EXT_shader_texture_lod") != std::string::npos ||
         line.find("GL_EXT_frag_depth") != std::string::npos))
      line = "\n";
    kept += line;
    i = e;
  }
  const std::set<std::string> &taken = taken_since(version);
  bool frag_color = false, frag_data = false;
  std::string r = map_idents(kept, [&](const std::string &id) -> std::string {
    if (taken.count(id)) return "nfc_" + id;
    if (version == 100) {
      if (id == "attribute") return "in";
      if (id == "varying") return fragment ? "in" : "out";
      auto t = TEXFN.find(id);
      if (t != TEXFN.end()) return t->second;
      if (id == "gl_FragColor") return frag_color = true, "nfc_FragColor";
      if (id == "gl_FragData") return frag_data = true, "nfc_FragData";
      if (id == "gl_FragDepthEXT") return "gl_FragDepth";
    }
    return id;
  });
  std::string head = "#version 310 es\n";
  if (frag_color) head += "layout(location = 0) out highp vec4 nfc_FragColor;\n";
  if (frag_data) head += "layout(location = 0) out highp vec4 nfc_FragData[1];\n";
  out = head + r;
  return true;
}

}  // namespace gc7000
