// EXIT: 3
// DIAG: refused: local access is outside its storage range
// find(p, pos, n) reads n characters of p.
#include <string>
static int f(const std::string &s) {
  char b[2] = {'a', 'b'};
  return (int)s.find(b, 0, 7);
}
int main() {
  std::string s("hello");
  return f(s);
}
