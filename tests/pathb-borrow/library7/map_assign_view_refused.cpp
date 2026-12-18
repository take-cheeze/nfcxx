// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::string_view holds a pointer into a string: the mapped value is not a kind the container may keep.
#include <map>
#include <string>
#include <string_view>
static int f() {
  std::map<int, std::string_view> m;
  std::string s("abc");
  m.insert_or_assign(1, std::string_view(s));
  return (int)m.size();
}
int main() { return f(); }
