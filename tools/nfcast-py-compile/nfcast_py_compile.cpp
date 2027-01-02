// nfcast-py precompiled tier (docs/notes/nfcast-py-faster-cpython.md): compile a Python source file to a
// bytecode image (State::compile_to_bytes) at build time, so a runtime (wasm, PSP, ...) can run it with
// State::exec_bytes without shipping the parser/compiler. The image is checksummed and structurally
// validated on load; quickening still happens at runtime, as with --bytes.
//
// Usage: nfcast-py-compile INPUT.py [-o OUTPUT.nfpyc]   (default: OUTPUT.nfpyc next to INPUT.py)
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "nfcast_py.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s INPUT.py [-o OUTPUT.nfpyc]\n", argv[0]);
    return 2;
  }
  std::string input = argv[1];
  std::string output;
  for (int i = 2; i < argc; i++) {
    if (std::string(argv[i]) == "-o" && i + 1 < argc) {
      output = argv[++i];
    } else {
      fprintf(stderr, "nfcast-py-compile: unknown argument '%s'\n", argv[i]);
      return 2;
    }
  }
  if (output.empty()) {
    output = input;
    auto dot = output.rfind('.');
    output = dot == std::string::npos ? output + ".nfpyc" : output.substr(0, dot) + ".nfpyc";
  }
  std::ifstream in(input, std::ios::binary);
  if (!in) {
    fprintf(stderr, "nfcast-py-compile: cannot read %s\n", input.c_str());
    return 1;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  nfcast::py::State S;
  nfcast::py::Result r;
  std::vector<std::uint8_t> image = S.compile_to_bytes(ss.str(), input, &r);
  if (image.empty()) {
    fprintf(stderr, "nfcast-py-compile: %s: %s\n", input.c_str(), r.message.c_str());
    for (auto& l : r.traceback) fprintf(stderr, "  %s\n", l.c_str());
    return 1;
  }
  std::ofstream out(output, std::ios::binary | std::ios::trunc);
  if (!out) {
    fprintf(stderr, "nfcast-py-compile: cannot write %s\n", output.c_str());
    return 1;
  }
  out.write(reinterpret_cast<const char*>(image.data()), static_cast<std::streamsize>(image.size()));
  return out ? 0 : 1;
}
