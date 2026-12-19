// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// vector<std::string_view>::emplace_back(std::string &) builds a view of the string, which the vector keeps: the contract copied the string
// as an element (it was accepted before the ninth batch, and v[0] dangled once s ended). The element must be a type that keeps no address.
#include <string>
#include <string_view>
#include <vector>
int main() {
  std::vector<std::string_view> v;
  {
    std::string s("abcdefghijklmnopqrstuvwxyz0123456789");
    v.emplace_back(s);
  }
  return v[0].size() > 0 ? 0 : 1;
}
