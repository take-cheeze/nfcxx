// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// emplace builds the key from a character array that a std::string_view key would keep by address: a local array is refused.
#include <map>
#include <string_view>
static int f() {
  std::map<std::string_view, int> m;
  char buf[4] = {'a', 'b', 'c', 0};
  m.emplace(buf, 1);
  return (int)m.size();
}
int main() { return f(); }
