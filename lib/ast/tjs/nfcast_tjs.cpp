// nfcast-tjs skeleton (M0): compiles and runs a trivial program.
#include "nfcast_tjs.hpp"

#include <cstdio>

namespace nfcast {
namespace tjs {

int run(State& s, std::string_view src) {
  // M0: just acknowledge the source. Real execution lands in M1+.
  (void)s;
  (void)src;
  std::fprintf(stdout, "nfcast-tjs: hello (source length %zu)\\n", src.size());
  return 0;
}

} // namespace tjs
} // namespace nfcast
