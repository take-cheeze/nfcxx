// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The same through the (n, value) vector constructor.
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&o,int k=0):x(o.x+k){ g=this; } static const S* g; };
const S* S::g=nullptr;
static int f(){ S a(5); { std::vector<S> v(3,a); } return S::g->x; }
int main(){ return f(); }
