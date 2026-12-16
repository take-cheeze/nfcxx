// EXIT: 1
// DIAG: inactive-loan
// A view used after the string it was made from is gone.
#include <string>
#include <string_view>
int main() {
  std::string_view v;
  {
    std::string s("abc");
    v = std::string_view(s.c_str(), 3);
  }
  return v.size() == 3 ? v[0] : 0;
}
