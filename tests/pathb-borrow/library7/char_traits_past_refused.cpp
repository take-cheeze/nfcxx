// EXIT: 3
// DIAG: refused: local access is outside its storage range
// The destination of copy holds 4 characters: a count of 8 is refused.
#include <string>
static int f() {
  char a[8] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
  char b[4];
  std::char_traits<char>::copy(b, a, 8);
  return b[0];
}
int main() { return f(); }
