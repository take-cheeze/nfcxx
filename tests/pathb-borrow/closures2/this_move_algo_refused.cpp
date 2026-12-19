// EXIT: 3
// DIAG: refused:
// The three-argument std::move(first, last, out) move-assigns elements (freeing buffers through operator delete): only the one-argument cast is a no-op.
#include <algorithm>
#include <vector>
struct A { int v = 7; int go(std::vector<std::vector<int>>& a, std::vector<std::vector<int>>& b); };
int A::go(std::vector<std::vector<int>>& a, std::vector<std::vector<int>>& b) {
  auto f = [this]() { return v; };
  std::move(a.begin(), a.end(), b.begin());
  return f();
}
