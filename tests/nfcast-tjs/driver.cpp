#include "nfcast_tjs.hpp"
#include "nfcast_tjs_lex.hpp"
#include "nfcast_tjs_parse.hpp"
#include <cstdio>
#include <string>

int main() {
  const char* src = "var x = 1 + 2;\nfunction f(a, b) { return a + b; }\nvar arr = [1, 2, 3];\nvar obj = { a: 1, b: 2 };\nvar d = %[ \"a\", 1, \"b\", 2 ];\nfor (var i = 0; i < 3; i++) { x += i; }\nwhile (x > 0) { x--; }\ndo { x++; } while (x < 5);\nswitch (x) { case 1: x = 10; break; default: x = 0; }\n";
  nfcast::tjs::Node* ast = nfcast::tjs::parse(src);
  if (!ast) { std::fprintf(stderr, "FAIL parse\n"); return 1; }
  nfcast::tjs::print_ast(ast);
  std::printf("nfcast-tjs M2 parser OK\n");
  return 0;
}
