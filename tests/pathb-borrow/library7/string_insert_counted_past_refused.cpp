// EXIT: 3
// DIAG: refused: local access is outside its storage range
// insert(pos, p, n) reads n characters of p: a count past the local array is refused.
#include <string>
static int f(std::string &s) {
  char b[2] = {'a', 'b'};
  s.insert(0, b, 6);
  return (int)s.size();
}
int main() {
  std::string s("hello");
  return f(s);
}
