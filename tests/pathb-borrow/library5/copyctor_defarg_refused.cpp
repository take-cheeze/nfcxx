// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A copy constructor with a defaulted extra parameter keeps the object's own address in a global: still a user-written copier, so the struct is not plain.
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&o,int k=0):x(o.x+k){ g=this; } static const S* g; };
const S* S::g=nullptr;
static int f(){ S a(5); { std::vector<S> v; v.push_back(a); } return S::g->x; }
int main(){ return f(); }
