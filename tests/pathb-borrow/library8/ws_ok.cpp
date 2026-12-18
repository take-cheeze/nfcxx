// EXIT: 0
// is >> std::ws: a library function of namespace std that libstdc++.so holds, named directly in the call, with a contract of its own.
#include <sstream>
#include <string>
static int f() {
  std::istringstream is("   42 rest");
  is >> std::ws;
  int n = 0;
  is >> n;
  is >> std::ws;
  std::string s;
  is >> s;
  return n + (int)s.size() - 46;
}
int main() { return f(); }
