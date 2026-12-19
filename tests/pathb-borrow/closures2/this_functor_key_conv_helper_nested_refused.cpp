// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A comparison or hash functor over a class type that is not the container's own key type (case y_helper_nested).
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
struct A { int v=7; int go(const std::map<const char*,int,std::less<std::string>>& m); };
template<class M> static int look(const M& m){ return (int)m.count("a key longer than the std::string small buffer, 44+ chars"); }
int A::go(const std::map<const char*,int,std::less<std::string>>& m){ auto f=[this]{return v;}; int c=look(m); return f()+c; }
