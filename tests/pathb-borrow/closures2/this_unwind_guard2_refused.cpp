// EXIT: 3
// DIAG: refused:
// The same through another throwing member.
void ext();
#include <vector>
template <class F> struct Guard { F f; int r = 0; ~Guard() { r = f(); } };
struct A { int v = 7; int go(std::vector<int>& vec); };
int A::go(std::vector<int>& vec) {
  auto f = [this]() { return v; };
  Guard<decltype(f)> g{f};
  ext(); return vec.at(5);
}
