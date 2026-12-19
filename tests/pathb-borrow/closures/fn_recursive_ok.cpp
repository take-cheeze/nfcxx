// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A recursive std::function captures itself by reference: a read of its own object.
#include <functional>
#include <vector>
int main() {
  std::vector<int> out;
  std::function<void(int)> walk = [&](int n) { if (n > 0) { out.push_back(n); walk(n - 1); } };
  walk(3);
  return (int)out.size();
}
