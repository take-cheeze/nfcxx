// EXIT: 3
// DIAG: refused: local access is outside its storage range
// The count is read from the pointer: more characters than the local array holds are refused.
#include <string>
static int f(std::string &s) {
  char b[2] = {'a', 'b'};
  s.replace(0, 1, b, 5);
  return (int)s.size();
}
int main() {
  std::string s("hello");
  return f(s);
}
