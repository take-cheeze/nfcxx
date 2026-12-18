// EXIT: 3
// DIAG: refused:
// A count_if predicate that resets the unique_ptr that owns the object.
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
struct A : Base { int v; int go(std::vector<int>& xs, std::unique_ptr<A>& u) { auto f = [this]() { return v; }; std::count_if(xs.begin(), xs.end(), [&u](int a) { u.reset(); return true; }); return f(); } };
int main() { auto u = std::make_unique<A>(); u->v = 7; std::vector<int> xs; xs.push_back(2); A* a = u.get(); printf("%d\n", a->go(xs, u)); }
