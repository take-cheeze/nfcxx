// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A move constructor with a defaulted extra parameter.
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&)=default; S(S&&o,int k=0) noexcept :x(o.x+k){ g=this; } static const S* g; };
const S* S::g=nullptr;
static int f(){ S a(5); { std::vector<S> v; v.push_back(a); v.push_back(a); } return S::g->x; }
int main(){ return f(); }
