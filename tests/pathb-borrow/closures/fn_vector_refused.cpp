// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// A loan-carrying function pushed into a vector.
#include <functional>
#include <vector>
int main() {
  int x = 1;
  std::function<int()> f = [&x] { return x; };
  std::vector<std::function<int()>> v;
  v.push_back(f);
  return v[0]();
}
