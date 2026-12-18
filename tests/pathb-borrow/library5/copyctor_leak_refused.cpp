// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A user-written copy constructor stores the source's address in a global: the library copy calls it unseen, so such a struct is not plain and the range constructor is refused.
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&o):x(o.x){ g=&o; } static const S *g; };
const S *S::g = nullptr;
static int f() {
  {
    S a[2] = {S(5), S(6)};
    std::vector<S> v(a, a + 1);
  }
  return S::g->x;   // g points at dead local a[0]
}
int main() { return f(); }
