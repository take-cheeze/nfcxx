// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A comparison or hash functor over a class type that is not the container's own key type (case y_pairkey).
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
struct A { int v=7; int go(const std::map<std::pair<const char*,int>,int,std::less<std::pair<std::string,int>>>& m); };
int A::go(const std::map<std::pair<const char*,int>,int,std::less<std::pair<std::string,int>>>& m){ auto f=[this]{return v;}; int c=(int)m.count(std::make_pair((const char*)"a key longer than the std::string small buffer, 44+ chars",1)); return f()+c; }
