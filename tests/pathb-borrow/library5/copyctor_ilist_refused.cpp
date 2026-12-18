// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same through an initializer_list constructor.
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&o):x(o.x){ g=&o; } static const S *g; };
const S *S::g = nullptr;
static int f() {
  { std::vector<S> v{S(1), S(2)}; }
  return S::g->x;   // g = element of the dead initializer_list backing array
}
int main() { return f(); }
