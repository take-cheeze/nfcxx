// EXIT: 1
// DIAG: loan-conflict
// A view read after the string it points into was appended to (the buffer may have moved).
#include <string>
#include <string_view>
int main() {
  std::string s("abc");
  std::string_view v = s;
  s += "defghijklmnopqrstuvwxyz0123456789";
  return v[0] == 'a' ? 0 : 1;
}
