// EXIT: 1
// DIAG: uninitialized
// The source of move is read for the whole count.
#include <string>
static int f() {
  char a[4];
  char b[4] = {0};
  std::char_traits<char>::move(b, a, 4);
  return b[0];
}
int main() { return f(); }
