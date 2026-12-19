// EXIT: 3
// DIAG: refused:
// std::equal over two ranges of different element types with a class-parameter closure: the library converts the second range's elements (case t_equal_conv_rev).
#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
struct A { int v=7; std::vector<std::string> ss{std::string(40,'a')}; std::vector<const char*> vp{"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}; int go(); };
int A::go(){ auto f=[this]{return v;}; bool b=std::equal(vp.begin(), vp.end(), ss.begin(), [](const std::string& a, const std::string& c){ return a.size()==c.size(); }); return f()+(int)b; }
