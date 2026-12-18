// EXIT: 3
// DIAG: a closure writes the container that the algorithm walks
// The closure appends to the vector it is called over: its write reaches the vector the iterators borrow.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  std::for_each(v.begin(), v.end(), [&](int x) { v.push_back(x); });
  return v[0];
}
