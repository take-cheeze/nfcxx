// EXIT: 0
// A buffer snprintf filled is a string that ends inside its count, so a string read of it (strlen, a std::string
// built from it) needs no zeroed buffer.
#include <cstdio>
#include <cstring>
#include <string>
std::string hex(unsigned long v) {
  char b[32];
  std::snprintf(b, sizeof b, "0x%lx", v);
  return b;
}
std::string two(int a, int b) {
  char buf[16];
  std::snprintf(buf, sizeof buf, "%d", a);
  std::string r = buf;
  std::snprintf(buf, sizeof buf, "%d", b);  // the same buffer again: a new string
  return r + buf;
}
int main() { return (hex(255).size() + std::strlen("x") + two(1, 2).size()) > 0 ? 0 : 1; }
