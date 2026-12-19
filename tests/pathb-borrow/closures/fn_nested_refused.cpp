// EXIT: 3
// DIAG: a closure refers to a std::function that holds references of this frame
// A function that captures another loan-carrying function by reference: its calls would run the other closure.
#include <functional>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(1);
  std::function<void()> f = [&] { v.push_back(2); };
  std::function<void()> g = [&] { f(); };
  int &r = v[0];
  g();
  return r;
}
