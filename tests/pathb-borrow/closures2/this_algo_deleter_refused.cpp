// EXIT: 3
// DIAG: refused:
// An algorithm whose lambda deletes the objects it walks: the lambda's operator() joins the call graph.
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>
#include <memory>
#include <map>
#include <algorithm>
#include <optional>
#include <any>
#include <string>
#include <utility>

struct A { int v = 7; int go(std::vector<std::unique_ptr<A>>& vs) { auto f = [this]() { return v; }; std::for_each(vs.begin(), vs.end(), [](std::unique_ptr<A>& p) { delete p.release(); }); return f(); } };
int main() { std::vector<std::unique_ptr<A>> vs; vs.push_back(std::make_unique<A>()); A* a = vs[0].get(); printf("%d\n", a->go(vs)); }
