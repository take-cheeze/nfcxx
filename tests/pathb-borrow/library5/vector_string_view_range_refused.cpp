// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A std::string_view holds a pointer, so a copy of one keeps its address: a vector of them built from a range is not described.
#include <string>
#include <string_view>
#include <vector>
static int f() {
  std::string s = "abc";
  std::string_view arr[1] = {std::string_view(s)};
  std::vector<std::string_view> v(arr, arr + 1);
  return (int)v[0].size();
}
int main() { return f(); }
