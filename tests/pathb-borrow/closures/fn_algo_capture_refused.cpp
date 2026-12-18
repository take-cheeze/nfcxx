// EXIT: 3
// DIAG: a closure refers to a std::function that holds references of this frame
// A closure passed to an algorithm that calls a loan-carrying function.
#include <algorithm>
#include <functional>
#include <vector>
int main() {
  std::vector<int> v, w;
  v.push_back(1);
  w.push_back(1);
  std::function<void()> f = [&] { v.push_back(2); };
  int &r = v[0];
  std::for_each(w.begin(), w.end(), [&](int) { f(); });
  return r;
}
