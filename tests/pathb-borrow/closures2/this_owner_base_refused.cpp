// EXIT: 3
// DIAG: refused:
// A shared_ptr<Base> reset where A derives from Base: no function of Base exists, but Base is not a plain type.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>
#include <deque>
#include <map>
#include <memory>
#include <algorithm>
#include <optional>

struct Base { int b; };
struct A : Base { int v; int go(std::shared_ptr<Base>& s) { auto f = [this]() { return v; }; s.reset(); return f(); } };
int main() { std::shared_ptr<Base> s = std::shared_ptr<Base>(new A); static_cast<A*>(s.get())->v = 7; A* a = static_cast<A*>(s.get()); printf("%d\n", a->go(s)); }
