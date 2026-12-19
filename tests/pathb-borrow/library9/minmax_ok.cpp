// EXIT: 0
// std::minmax(a, b) of builtin values: a pair of references, each member either argument; used while both arguments live.
#include <algorithm>
static int spread(int a, int b) {
  auto p = std::minmax(a, b);
  return p.second - p.first;
}
static long both(const long &a, const long &b) {
  const std::pair<const long &, const long &> p = std::minmax(a, b);
  return p.first * 10 + p.second;
}
int main() {
  int x = 3, y = 9;
  long u = 4, v = 2;
  auto p = std::minmax(x, y);
  y = 1; // the pair still refers to y: reading it afterwards sees the new value, no conflict (shared loans)
  return (spread(x, y) + (int)both(u, v) + p.first + p.second) >= 0 ? 0 : 1;
}
