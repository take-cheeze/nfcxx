// EXIT: 0
// std::move and std::forward are casts: the same address back, for any type (a pair of __int128 has no layout; a struct of an anonymous
// namespace is mangled with the unit's private marker), and std::addressof the address of its argument.
#include <memory>
#include <string>
#include <utility>
#include <vector>
namespace { struct Rec { int a; std::string s; }; }
template <class T> static T pass(T &&t) { return std::forward<T>(t); }
static int f() {
  Rec r{1, "x"};
  Rec r2 = pass(std::move(r));
  std::pair<__int128, __int128> p{1, 2};
  auto p2 = std::move(p);
  int v = 3;
  int *q = std::addressof(v);
  return r2.a + (int)p2.first + *q;
}
int main() { return f(); }
