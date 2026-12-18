// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same through push_back (the copy mode's plain rule, which is also on main).
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&o):x(o.x){ g=&o; } static const S *g; };
const S *S::g = nullptr;
static int f() {
  std::vector<S> v;
  { S a(5); v.push_back(a); }
  return S::g->x;
}
int main() { return f(); }
