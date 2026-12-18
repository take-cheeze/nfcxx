// EXIT: 3
// DIAG: refused: local access is outside its storage range
// The counted overload reads n characters of its pointer: a count past the local array is refused.
#include <string_view>
static int f(std::string_view v) {
  char b[2] = {'a', 'b'};
  return (int)v.find(b, 0, 5);
}
int main() { return f("x"); }
