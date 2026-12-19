// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A comparison or hash functor over a class type that is not the container's own key type (case y_umap_find).
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
struct A { int v=7; int go(const std::unordered_map<const char*,int,std::hash<std::string>,std::equal_to<std::string>>& m); };
int A::go(const std::unordered_map<const char*,int,std::hash<std::string>,std::equal_to<std::string>>& m){ auto f=[this]{return v;}; auto it=m.find("a key longer than the std::string small buffer, 44+ chars"); return f()+(int)(it==m.end()); }
