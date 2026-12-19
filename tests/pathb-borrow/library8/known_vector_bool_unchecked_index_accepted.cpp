// EXIT: 0
// KNOWN GAP (as for std::vector<T>::operator[]): the index of a vector<bool> and the offset of its iterator are not checked against the size.
#include <vector>
static int f() {
  std::vector<bool> v(4, false);
  bool b = v[100];
  return b ? 1 : 0;
}
int main() { return f(); }
