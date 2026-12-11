// Runs SRC/CMakeLists.txt the way `cmake -S SRC -B BIN` configures it (no generator): tests/nfcast-cmake/run.sh compares
// what it prints on stderr with what CMake printed (the expected.txt next to it, tests/nfcast-cmake/regen.sh).
// NFCAST_CMAKE_GRAPH=1 prints what the dependency graph does on stdout (GraphEvent).
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>

#include "nfcast_cmake.hpp"

int main(int argc, char** argv) {
  if (argc != 3) {
    std::fprintf(stderr, "usage: driver SRC BIN\n");
    return 2;
  }
  std::string src = argv[1], bin = argv[2];
  std::ifstream f(src + "/CMakeLists.txt", std::ios::binary);
  if (!f) {
    std::fprintf(stderr, "cannot read %s/CMakeLists.txt\n", src.c_str());
    return 2;
  }
  std::ostringstream ss;
  ss << f.rdbuf();
  nfcast::cmake::State S(src, bin);
  if (const char* g = std::getenv("NFCAST_CMAKE_GRAPH"); g && *g && *g != '0')
    S.on_graph = [](const nfcast::cmake::GraphEvent& e) {
      static const char* kinds[] = {"defer", "start", "commit", "wait", "discard"};
      std::printf("graph: %-7s %-7s %s", kinds[e.kind], e.what.c_str(), e.at.c_str());
      for (std::size_t i = 0; i < e.after.size(); ++i) std::printf("%s%s", i ? ", " : "  after ", e.after[i].c_str());
      std::printf("\n");
    };
  nfcast::cmake::Result r = S.exec(ss.str(), S.get("CMAKE_CURRENT_LIST_FILE").value_or(src + "/CMakeLists.txt"));
  if (!r.ok()) {
    std::printf("-- Configuring incomplete, errors occurred!\n");  // on stdout, as CMake
    return 1;
  }
  // as cmake: generate the build files after the configure (build.ninja in the binary directory)
  nfcast::cmake::Result g = S.generate_ninja();
  if (!g.ok()) {
    std::fprintf(stderr, "CMake Generate step failed: %s\n", g.error.c_str());
    return 1;
  }
  return 0;
}
