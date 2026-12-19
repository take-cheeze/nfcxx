// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A program class in namespace __gnu_cxx is not library code: only the identifiers the library defines there are plain.
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
struct A; extern A* g;
namespace __gnu_cxx { struct hash { size_t operator()(int) const; }; }
struct A { int v=7; int go(::std::unordered_set<int,__gnu_cxx::hash>& c); };
static void kill_(){ if(g){A* t=g; g=nullptr; delete t;} }size_t __gnu_cxx::hash::operator()(int x) const { kill_(); return x; }
int A::go(::std::unordered_set<int,__gnu_cxx::hash>& c){ auto f=[this]{return v;}; (void)c.count(1); return f(); }
