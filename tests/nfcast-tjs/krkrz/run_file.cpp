#include "nfcast_tjs.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
int main(int argc, char** argv) {
  if (argc < 2) { std::fprintf(stderr, "usage: run_file <file.tjs>\n"); return 2; }
  std::ifstream f(argv[1]);
  if (!f) { std::fprintf(stderr, "cannot open: %s\n", argv[1]); return 2; }
  std::stringstream buf; buf << f.rdbuf();
  try {
    nfcast::tjs::run_source(buf.str());
  } catch (const std::exception& e) {
    std::fprintf(stderr, "ERROR: %s\n", e.what());
    return 1;
  } catch (...) {
    std::fprintf(stderr, "ERROR: unknown\n");
    return 1;
  }
  std::printf("OK\n");
  return 0;
}
