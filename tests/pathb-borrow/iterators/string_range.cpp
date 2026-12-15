// EXIT: 0
// A range-based for over a std::string, const and not, and an explicit iterator loop, through the string iterator
// contracts of scripts/pathb-containers.effects (begin()/end() and cbegin()/cend() of __cxx11::basic_string<char>).
#include <string>
static int count(const std::string &s, char c) {
  int n = 0;
  for (char x : s) n += x == c;
  for (auto it = s.cbegin(); it != s.cend(); ++it) n += *it == c;
  return n;
}
static void upper(std::string &s) {
  for (char &x : s)
    if (x >= 'a' && x <= 'z') x -= 32;
}
int main() {
  std::string s("abca");
  upper(s);
  return count(s, 'A') == 4 ? 0 : 1;
}
