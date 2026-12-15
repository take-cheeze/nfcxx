// std::string through the trusted contracts of scripts/pathb-string.effects: every function of the program is
// checked (no refusal note), the library bodies behind the contracts are not.
#include <string>
static std::string greet(const std::string &who) {
  std::string s = "hello, ";
  s += who;
  s.push_back('!');
  return s;
}
int main() {
  std::string w("world");
  std::string g = greet(w);
  std::string t = g.substr(0, 5) + std::to_string(42);
  return g.size() == 13 && t == "hello42" && g.find('w') == 7 ? 0 : 1;
}
