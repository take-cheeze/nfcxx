#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include "nfcast_tjs_compile.hpp"
#include "nfcast_tjs_vm.hpp"
#include <cstdio>
#include <string>

int main() {
  const char* src = "\"abcdef\".replace(/cd/, \"ab\");\nvar x = 10 / 2;\n";
  auto toks = nfcast::tjs::tokenize(src);
  for (auto& t : toks) {
    if (t.kind == nfcast::tjs::TK_REGEX) {
      std::printf("REGEX token: pattern=%s flags=%s\n", t.value.c_str(), t.flags.c_str());
    }
  }
  nfcast::tjs::Node* ast = nfcast::tjs::parse(src);
  if (!ast) { std::fprintf(stderr, "FAIL parse\n"); return 1; }
  nfcast::tjs::print_ast(ast);
  std::printf("nfcast-tjs M1+regex OK\n");
  return 0;
}
