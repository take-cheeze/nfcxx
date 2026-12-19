// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// any_of with a closure that captures a std::string by value: the algorithm copies the closure (allocating).
#include <algorithm>
#include <string>
#include <vector>
struct A { int v = 7; int go(std::vector<int>& xs, const std::string& key); };
int A::go(std::vector<int>& xs, const std::string& key) {
  auto f = [this]() { return v; };
  std::string k = key;
  bool any = std::any_of(xs.begin(), xs.end(), [k](int x) { return (int)k.size() == x; });
  return f() + any;
}
