// EXIT: 3
// DIAG: refused:
// A comparison or hash functor over a class type that is not the container's own key type (case y_equal_range).
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
struct A { int v=7; int go(const std::multimap<const char*,int,std::less<std::string>>& m); };
int A::go(const std::multimap<const char*,int,std::less<std::string>>& m){ auto f=[this]{return v;}; auto r=m.equal_range("a key longer than the std::string small buffer, 44+ chars"); return f()+(int)(r.first==r.second); }
