// EXIT: 1
// DIAG: uninitialized
// The characters read by insert(pos, p, n) must be initialized.
#include <string>
static int f(std::string &s) {
  char b[4];
  b[0] = 'a';
  s.insert(0, b, 3);
  return (int)s.size();
}
int main() {
  std::string s("hello");
  return f(s);
}
