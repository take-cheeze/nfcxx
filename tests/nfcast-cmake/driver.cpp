// Runs SRC/CMakeLists.txt the way `cmake -S SRC -B BIN` configures it (no generator): tests/nfcast-cmake/run.sh compares
// what it prints on stderr with what CMake printed (the expected.txt next to it, tests/nfcast-cmake/regen.sh).
#include <cstdio>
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
  nfcast::cmake::Result r = S.exec(ss.str(), S.get("CMAKE_CURRENT_LIST_FILE").value_or(src + "/CMakeLists.txt"));
  if (!r.ok()) {
    std::fprintf(stderr, "-- Configuring incomplete, errors occurred!\n");
    return 1;
  }
  return 0;
}
