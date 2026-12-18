// EXIT: 3
// DIAG: refused:
// A for_each lambda that clears the vector of unique_ptr that owns the object.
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
struct A : Base { int v; int go(std::vector<int>& xs, std::vector<std::unique_ptr<A>>& u) { auto f = [this]() { return v; }; std::for_each(xs.begin(), xs.end(), [&u](int a) { u.clear(); }); return f(); } };
int main() { std::vector<std::unique_ptr<A>> u; u.push_back(std::make_unique<A>()); u[0]->v = 7; std::vector<int> xs; xs.push_back(2); A* a = u[0].get(); printf("%d\n", a->go(xs, u)); }
