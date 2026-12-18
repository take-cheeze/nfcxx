// EXIT: 3
// DIAG: a closure writes memory the caller owns that another argument may reach
// The closure appends to the parameter the algorithm walks: iterator invalidation.
#include <algorithm>
#include <vector>
static void grow(std::vector<int> &v) {
  std::for_each(v.begin(), v.end(), [&](int x) { v.push_back(x); });
}
int main() {
  std::vector<int> v;
  v.push_back(1);
  grow(v);
  return (int)v.size();
}
