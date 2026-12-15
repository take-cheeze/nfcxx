// EXIT: 0
// std::initializer_list begin, end and size on a local list.
#include <initializer_list>
int main() {
  std::initializer_list<int> xs = {1, 2, 3};
  int s = (int)xs.size();
  for (const int *p = xs.begin(); p != xs.end(); ++p) s += *p;
  return s == 9 ? 0 : 1;
}
