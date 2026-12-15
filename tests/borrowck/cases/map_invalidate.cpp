// A pointer to a std::map's mapped value used after clear(), which frees the node: the pointer keeps the map borrowed
// (operator[] returns memory the map owns), so the clear is a loan conflict.
#include <map>
int main() {
  std::map<long, long> m;
  long *v = &m[1];
  m.clear();
  *v = 2;
  return 0;
}
