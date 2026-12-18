// EXIT: 0
// DIAG: ok: local lifetime checks passed
// The container's own comparison functor over a scalar key (map<int, int> with less<int>) is plain; a string key's find needs a string temporary, which is refused.
#include <map>
struct A {
  int v = 7;
  int go(const std::map<int, int>& m);
};
int A::go(const std::map<int, int>& m) {
  auto f = [this]() { return v; };
  return f() + (int)m.count(3) + (int)m.size();
}
