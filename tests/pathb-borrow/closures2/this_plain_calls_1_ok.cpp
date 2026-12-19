// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Non-allocating library calls (vector<int> reads, std::sort and std::count_if with a closure over this, std::string reads) beside a closure over this.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>
struct A {
  std::vector<int> xs;
  std::string s;
  int k = 2;
  int go() {
    auto f = [this](int x) { return x * k; };
    int t = 0;
    for (int i = 0; i < (int)xs.size(); i++) t += f(xs[i]);
    std::sort(xs.begin(), xs.end(), [this](int a, int b) { return a * k < b * k; });
    t += (int)std::count_if(xs.begin(), xs.end(), [this](int x) { return x > k; });
    return t + (int)s.size() + (s.empty() ? 0 : s[0]);
  }
};
int main() {
  A a;
  a.xs.push_back(1);
  a.s = "abc";
  printf("%d\n", a.go());
}
