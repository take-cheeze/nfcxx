// EXIT: 0
// std::char_traits<char>::copy and move are memcpy and memmove.
#include <string>
static int f() {
  char a[8] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
  char b[8] = {0};
  std::char_traits<char>::copy(b, a, 8);
  std::char_traits<char>::move(b, a + 0, 4);
  const char lit[4] = {'1', '2', '3', '4'};
  char c[4];
  std::char_traits<char>::copy(c, lit, 4);
  return b[0] + c[3];
}
int main() { return f(); }
