// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// map<const char*,int,less<std::string>>::count: less<string> builds a temporary string per comparison (operator new), outside the call graph.
#include <map>
#include <functional>
#include <string>
struct A { int v = 7; int go(const std::map<const char*, int, std::less<std::string>>& m); };
int A::go(const std::map<const char*, int, std::less<std::string>>& m) {
  auto f = [this]() { return v; };
  const char* key = "a key longer than the std::string small buffer, 44+ chars";
  int c = (int)m.count(key);   // less<std::string> builds a temporary std::string from key: operator new / delete
  return f() + c;
}
