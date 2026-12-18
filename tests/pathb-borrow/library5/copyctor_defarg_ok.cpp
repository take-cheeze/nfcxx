// EXIT: 0
// A copy constructor with a defaulted parameter that only copies members is implicit-like: the struct stays plain (control).
#include <vector>
struct S { int x; S(int v):x(v){} S(const S&o,int k=0):x(o.x+k){ } };
static int f(){ std::vector<S> v; { S a(5); v.push_back(a); v.reserve(1000);} return v[0].x; }
int main(){ return f(); }
