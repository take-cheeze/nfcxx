#include "nfcast_tjs.hpp"
#include <cstdio>
#include <string>

int main() {
  nfcast::tjs::State s;
  const char* src = "var x = 1 + 2;";
  if (nfcast::tjs::run(s, src) != 0) {
    std::fprintf(stderr, "FAIL run\\n");
    return 1;
  }
  std::fprintf(stdout, "nfcast-tjs M0 skeleton OK\\n");
  return 0;
}
