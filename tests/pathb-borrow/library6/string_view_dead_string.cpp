// EXIT: 1
// DIAG: inactive-loan
// The second view of a two-view call is used too: the string behind it ended.
#include <string>
#include <string_view>
static int f() {
  std::string a("abc");
  std::string_view v(a);
  std::string_view w;
  {
    std::string b("b");
    w = std::string_view(b);
  }
  return v.compare(w) + (int)v.find(w);
}
int main() { return f(); }
