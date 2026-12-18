// EXIT: 3
// DIAG: refused:
// A std::variant that holds the owner of the object, assigned while a closure over this is live.
#include <cstdio>
#include <memory>
#include <variant>
struct A {
  int v = 7;
  int go(std::variant<int, std::unique_ptr<A>>& s) {
    auto f = [this] { return v; };
    s = 0;
    return f();
  }
};
int main() {
  std::variant<int, std::unique_ptr<A>> s = std::make_unique<A>();
  A* a = std::get<1>(s).get();
  printf("%d\n", a->go(s));
}
