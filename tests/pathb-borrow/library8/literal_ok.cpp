// EXIT: 0
// A string literal forwarded into a pair, a map, a vector or a function that takes `const char (&)[N]`: std::forward of a reference to a character
// array has a contract, an array of const char has a layout (so a first-party function over one is inferred), and the container members that
// build an element from it take the array as external memory (a literal).
#include <map>
#include <string>
#include <utility>
#include <vector>
static int first(const char (&a)[4]) { return a[0]; }
static std::pair<std::string, int> make(int n) { return std::pair<std::string, int>("lit", n); }
static int f(std::vector<std::string> &v, std::vector<std::pair<std::string, int>> &w) {
  std::map<std::string, int> m;
  m.emplace("one", 1);
  m.emplace("two", 2);
  v.emplace_back("abc");
  v.push_back("def");
  w.push_back(std::pair<std::string, int>("k", 5));
  std::pair<std::string, int> p = make(3);
  return first("xyz") + p.second + (int)m.size() + (int)v.size() + (int)w.size();
}
int main() {
  std::vector<std::string> v;
  std::vector<std::pair<std::string, int>> w;
  return f(v, w) > 0 ? 0 : 1;
}
