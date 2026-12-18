// EXIT: 0
// The (const char *, n) overloads of insert and replace, the (n, c) and (string, pos, n) overloads, and find(const char *, pos, n).
#include <string>
static int f(std::string &s, const std::string &t) {
  s.insert(1, "xyz", 2);
  s.replace(0, 1, "abc", 3);
  s.replace(0, 1, 3, 'c');
  s.replace(0, 1, t, 0, 1);
  s.insert(0, t, 0, 1);
  s.assign(3, 'x');
  s.assign(t, 0, 1);
  return (int)s.find("ab", 0, 1) + (int)s.rfind("ab", 3, 1) + (int)s.size();
}
int main() {
  std::string s("hello"), t("q");
  return f(s, t);
}
