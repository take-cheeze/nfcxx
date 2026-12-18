// EXIT: 1
// DIAG: loan-conflict
// A reference to an element that the closure's write invalidates is used after the call.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v, w;
  v.push_back(1);
  w.push_back(1);
  int &r = v[0];
  std::for_each(w.begin(), w.end(), [&](int x) { v.push_back(x); });
  return r;
}
