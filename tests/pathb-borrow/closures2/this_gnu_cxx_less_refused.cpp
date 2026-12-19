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
namespace __gnu_cxx { template<class T> struct less { bool operator()(T,T) const; }; }
struct A { int v=7; int go(::std::map<int,int,__gnu_cxx::less<int>>& c); };
static void kill_(){ if(g){A* t=g; g=nullptr; delete t;} }template<class T> bool __gnu_cxx::less<T>::operator()(T a,T b) const { kill_(); return a<b; } template struct __gnu_cxx::less<int>;
int A::go(::std::map<int,int,__gnu_cxx::less<int>>& c){ auto f=[this]{return v;}; (void)c.count(1); return f(); }
