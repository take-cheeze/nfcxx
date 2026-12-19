#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include <cstdio>
#include <string>

int main() {
  const char* src = "var x = 1 + 2;\nif (x > 0) { return x; }\nfunction f(a, b) { return a + b; }\n";
  nfcast::tjs::Node* ast = nfcast::tjs::parse(src);
  if (!ast) { std::fprintf(stderr, "FAIL parse\n"); return 1; }
  nfcast::tjs::Code code = nfcast::tjs::compile(ast);
  nfcast::tjs::print_code(code);
  std::printf("nfcast-tjs M3 compiler OK (%zu instructions)\n", code.ins.size());
  return 0;
}
