// EXIT: 3
// DIAG: refused:
// vec.at() throws (message allocated through a replaced operator new) and the local guard's destructor then uses the closure: throwing members and program destructors are refused.
#include <vector>
template <class F> struct Guard { F f; int r = 0; ~Guard() { r = f(); } };
struct A { int v = 7; int go(std::vector<int>& vec); };
int A::go(std::vector<int>& vec) {
  auto f = [this]() { return v; };
  Guard<decltype(f)> g{f};
  return vec.at(5);
}
