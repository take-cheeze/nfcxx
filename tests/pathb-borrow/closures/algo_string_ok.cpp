// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Algorithms over a std::string's iterators with closures that capture by reference, and one that captures nothing.
#include <algorithm>
#include <string>
#include <vector>
int main() {
  std::string s = "hello";
  int k = 1;
  std::sort(s.begin(), s.end(), [&](char a, char b) { return (a + k) < (b + k); });
  long n = std::count_if(s.begin(), s.end(), [&](char c) { return c == 'l'; });
  std::vector<int> v;
  v.push_back(1);
  n += std::count_if(v.begin(), v.end(), [](int c) { return c == 3; });
  return (int)n;
}
