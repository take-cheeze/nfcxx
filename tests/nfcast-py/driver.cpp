// Runs a Python file on nfcast-py (tests/nfcast-py/run.sh): stdout is the program's, an uncaught exception goes to stderr
// as a traceback and exits 1. NFCAST_PY_GC_STRESS=1 collects at every safe point. With --bytes the file is compiled to a
// bytecode image by one State and run from the image by another.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "nfcast_py.hpp"

int main(int argc, char** argv) {
  bool bytes = argc > 2 && std::string(argv[1]) == "--bytes";
  bool image = argc > 2 && std::string(argv[1]) == "--image";
  if (bytes || image) argv++;
  if (argc < 2) {
    fprintf(stderr, "usage: %s [--bytes | --image] FILE\n", argv[0]);
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    fprintf(stderr, "%s: cannot read %s\n", argv[0], argv[1]);
    return 2;
  }
  std::stringstream ss;
  ss << in.rdbuf();
  nfcast::py::State S;
  const char* stress = getenv("NFCAST_PY_GC_STRESS");
  S.gc_stress = stress && *stress == '1';
  nfcast::py::Result r;
  if (bytes) {
    std::vector<std::uint8_t> image;
    {
      nfcast::py::State C;
      image = C.compile_to_bytes(ss.str(), argv[1], &r);
    }
    if (!image.empty()) r = S.exec_bytes(image.data(), image.size());
  } else if (image) {
    std::string text = ss.str();  // one temporary: iterators from two ss.str() calls would not mix
    std::vector<std::uint8_t> data(text.begin(), text.end());
    r = S.exec_bytes(data.data(), data.size());
  } else {
    r = S.exec(ss.str(), argv[1]);
  }
  fflush(stdout);
  if (r.status == nfcast::py::Result::Error) {
    fprintf(stderr, "Traceback (most recent call last):\n");
    for (auto& l : r.traceback) fprintf(stderr, "  %s\n", l.c_str());
    fprintf(stderr, "%s%s%s\n", r.exc_type.c_str(), r.message.empty() ? "" : ": ", r.message.c_str());
    return 1;
  }
  if (r.status == nfcast::py::Result::Suspended) {
    fprintf(stderr, "suspended at the top level (no host to resume it)\n");
    return 1;
  }
  return 0;
}
