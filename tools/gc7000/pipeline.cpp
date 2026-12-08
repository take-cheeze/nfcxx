// GLSL to optimized SPIR-V through glslang and spirv-opt (pipeline.hpp).
#include "pipeline.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unistd.h>

#include "glsl.hpp"

namespace gc7000 {

static std::string slurp(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static std::string quote(const std::string &s) {
  std::string r = "'";
  for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return r + "'";
}

bool glsl_to_spirv(const std::string &src, bool frag, std::vector<uint32_t> &words, std::string &err) {
  std::string es;
  if (!to_es310(src, frag, es, err)) return false;
  const char *tmp = getenv("TMPDIR");
  std::string dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/gc7000.XXXXXX";
  std::vector<char> d(dir.begin(), dir.end());
  d.push_back(0);
  if (!mkdtemp(d.data())) return err = "cannot make a temporary directory", false;
  dir = d.data();
  std::string stage = frag ? "frag" : "vert";
  std::string g = dir + "/s." + stage, spv = dir + "/s.spv", opt = dir + "/s.o.spv", log = dir + "/log";
  std::ofstream(g) << es;
  const char *glslang = getenv("GLSLANG"), *spirv_opt = getenv("SPIRV_OPT");
  // desktop sources written for Vulkan (push constants) need its rules; everything else is OpenGL's
  bool vulkan = es.find("push_constant") != std::string::npos;
  std::string cmd = quote(glslang ? glslang : "glslang") + (vulkan ? " -V" : " -G") +
                    " --auto-map-locations --auto-map-bindings -S " + stage + " -o " + quote(spv) + " " + quote(g) +
                    " > " + quote(log) + " 2>&1 && " + quote(spirv_opt ? spirv_opt : "spirv-opt") + " -O " +
                    quote(spv) + " -o " + quote(opt) + " >> " + quote(log) + " 2>&1";
  int rc = system(cmd.c_str());
  bool ok = rc == 0;
  if (!ok) {
    std::string l = slurp(log), first;
    std::istringstream is(l);
    for (std::string line; std::getline(is, line);)
      if (line.find("ERROR") != std::string::npos || line.find("error") != std::string::npos) {
        first = line;
        break;
      }
    err = "glslang: " + (first.empty() ? std::string("failed") : first);
  } else {
    std::string b = slurp(opt);
    words.resize(b.size() / 4);
    for (size_t i = 0; i < words.size(); i++)
      words[i] = (uint8_t)b[4 * i] | (uint8_t)b[4 * i + 1] << 8 | (uint8_t)b[4 * i + 2] << 16 |
                 (uint32_t)(uint8_t)b[4 * i + 3] << 24;
  }
  for (const std::string &f : {g, spv, opt, log}) std::remove(f.c_str());
  rmdir(dir.c_str());
  return ok;
}

bool optimize_spirv(const std::vector<uint32_t> &in, std::vector<uint32_t> &words, std::string &err) {
  const char *tmp = getenv("TMPDIR");
  std::string dir = std::string(tmp && *tmp ? tmp : "/tmp") + "/gc7000.XXXXXX";
  std::vector<char> d(dir.begin(), dir.end());
  d.push_back(0);
  if (!mkdtemp(d.data())) return err = "cannot make a temporary directory", false;
  dir = d.data();
  std::string spv = dir + "/s.spv", opt = dir + "/s.o.spv", log = dir + "/log";
  std::ofstream(spv, std::ios::binary).write((const char *)in.data(), (std::streamsize)in.size() * 4);
  const char *spirv_opt = getenv("SPIRV_OPT");
  std::string cmd = quote(spirv_opt ? spirv_opt : "spirv-opt") + " -O " + quote(spv) + " -o " + quote(opt) + " > " +
                    quote(log) + " 2>&1";
  bool ok = system(cmd.c_str()) == 0;
  if (!ok) {
    err = "spirv-opt: " + slurp(log);
    while (!err.empty() && err.back() == '\n') err.pop_back();
  } else {
    std::string b = slurp(opt);
    words.resize(b.size() / 4);
    for (size_t i = 0; i < words.size(); i++)
      words[i] = (uint8_t)b[4 * i] | (uint8_t)b[4 * i + 1] << 8 | (uint8_t)b[4 * i + 2] << 16 |
                 (uint32_t)(uint8_t)b[4 * i + 3] << 24;
  }
  for (const std::string &f : {spv, opt, log}) std::remove(f.c_str());
  rmdir(dir.c_str());
  return ok;
}

}  // namespace gc7000
