// EXIT: 0
// std::advance on a raw pointer into a local array: the pointer stays a pointer into that array (advance).
#include <iterator>
int main() {
  int a[4] = {1, 2, 3, 4};
  const int *p = a;
  std::advance(p, 2);
  return *p == 3 ? 0 : 1;
}
