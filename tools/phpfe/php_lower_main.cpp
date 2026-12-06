// php_lower: prints the Path B IR module of a PHP source file on stdout (php_lower.hpp, docs/notes/php-pathb.md).
//
//   php_lower prog.php > prog.ir
//
// Exit status: 0 the module is printed; 3 refused (a construct outside the subset; nothing on stdout); 1 a syntax error
// or a file that cannot be read; 2 usage.
#include <cstdio>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>

#include "php_lower.hpp"

int main(int argc, char **argv) {
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s prog.php\n", argv[0]);
    return 2;
  }
  std::ifstream in(argv[1], std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "%s: cannot open\n", argv[1]);
    return 1;
  }
  std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  try {
    php::Program prog = php::parse(src);
    std::string ir = php::lower_module(prog, argv[1]);
    std::fwrite(ir.data(), 1, ir.size(), stdout);
  } catch (const php::Refused &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 3;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "%s: %s\n", argv[1], e.what());
    return 1;
  }
  return 0;
}
