// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Non-allocating library calls on other objects (vector<int>::size, operator[], std::find, std::sort) while a closure over this is live.
#include <algorithm>
#include <cstdio>
#include <vector>
struct A {
  int v = 7;
  int go(std::vector<int>& o) {
    auto f = [this] { return v; };
    std::sort(o.begin(), o.end());
    return f() + (int)o.size() + (o.empty() ? 0 : o[0]) + (std::find(o.begin(), o.end(), 3) != o.end());
  }
};
int main() {
  A a;
  std::vector<int> o;
  o.push_back(1);
  printf("%d\n", a.go(o));
}
