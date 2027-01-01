// The buffer has no terminator that is known: the constructor may read bytes that are not initialized. (Before, its inferred
// summary read one character.)
// EXIT: 3
// DIAG: refused: string or counted argument may read bytes not known to be initialized
// ALL: 3
#include <string_view>
int main() {
  char b[8];
  b[0] = 'a';
  std::string_view v(b);
  return (int)v.size();
}
