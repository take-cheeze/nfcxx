// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A std::string read (size, compare, operator[]) and a unique_ptr<int> read beside a closure over this: no allocation, no free.
#include <memory>
#include <string>
struct A {
  int v = 7;
  int go(const std::string& s, const std::unique_ptr<int>& u) {
    auto f = [this] { return v; };
    return f() + (int)s.size() + (s.empty() ? 0 : s[0]) + (s.compare("x") == 0) + (u.get() ? *u.get() : 0);
  }
};
int main() {
  A a;
  std::string s = "abc";
  std::unique_ptr<int> u(new int(3));
  return a.go(s, u) > 0 ? 0 : 1;
}
