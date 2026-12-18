// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A std::function over parameters: reads the key, writes the output; the summary gives the helper write access to its out parameter.
#include <functional>
#include <vector>
static void fill(std::vector<int> &out, int n) {
  std::function<void(int)> f = [&](int i) { out.push_back(i); };
  for (int i = 0; i < n; i++) f(i);
}
int main() {
  std::vector<int> v;
  fill(v, 3);
  return (int)v.size();
}
