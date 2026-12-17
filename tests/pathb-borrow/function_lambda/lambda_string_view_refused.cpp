// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A captured std::string_view of a local std::string: a pointer and a length, the address kept.
#include <functional>
#include <string>
#include <string_view>
static std::function<int()> make() {
  std::string s = "abc";
  std::string_view v = s;
  return [v]() { return (int)v.size(); };
}
int main() { return make()(); }
