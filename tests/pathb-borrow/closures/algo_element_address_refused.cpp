// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// The closure keeps the address of the element it is given in a captured pointer.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  int *p = 0;
  std::for_each(v.begin(), v.end(), [&](int &x) { p = &x; });
  return *p;
}
