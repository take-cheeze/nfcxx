// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// operator=(S) by value (mangled aSE2S_) that keeps its address in a global.
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&)=default; S& operator=(S o){ x=o.x; g=this; return *this; } static const S* g; };
const S* S::g=nullptr;
static int f(){ S a(5); { std::vector<S> v; v.push_back(a); v.push_back(a); v.erase(v.begin()); } return S::g->x; }
int main(){ return f(); }
