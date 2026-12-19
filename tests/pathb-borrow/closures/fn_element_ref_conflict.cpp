// EXIT: 1
// DIAG: loan-conflict
// The call appends to a vector whose element reference is still used.
#include <functional>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(1);
  std::function<void()> f = [&] { v.push_back(2); };
  int &r = v[0];
  f();
  return r;
}
