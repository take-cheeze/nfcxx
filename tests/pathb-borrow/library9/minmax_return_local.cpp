// EXIT: 1
// DIAG: return-local-address: 
// A pair of references into a local (and into a by-value parameter) is returned from the function that made them.
#include <algorithm>
#include <utility>
std::pair<const int &, const int &> make(int a) {
  int b = 2;
  return std::minmax(a, b);
}
int main() {
  auto p = make(5);
  return p.first;
}
