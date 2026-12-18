// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// The closure's call operator stores the address of a local into a captured pointer: its summary is refused, so is the call.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  int *p = 0;
  {
    int b = 2;
    std::for_each(v.begin(), v.end(), [&](int) { p = &b; });
  }
  return *p;
}
