// EXIT: 1
// DIAG: loan-conflict
// A view of a string that is appended to afterwards may point to freed characters: the search uses the view's pointer at the call.
#include <string>
#include <string_view>
static int f() {
  std::string s("abc");
  std::string_view v(s);
  s += "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
  return v.starts_with('a');
}
int main() { return f(); }
