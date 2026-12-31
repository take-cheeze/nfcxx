// EXIT: 0
// std::move_iterator<int *>: ++, += and -- move the one pointer it holds within the array it points into.
#include <iterator>
int main() {
  int a[4] = {1, 2, 3, 4};
  std::move_iterator<int *> it(a);
  ++it;
  it += 1;
  --it;
  return *it.base() == 2 ? 0 : 1;
}
