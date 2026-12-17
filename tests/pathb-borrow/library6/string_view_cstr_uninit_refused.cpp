// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// A `const char *` argument is read to its terminator: a buffer that is not initialized is refused.
#include <string_view>
static int f(std::string_view v) {
  char b[4];
  return v.compare(b);
}
int main() { return f("x"); }
