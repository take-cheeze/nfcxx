// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// std::string::erase(iterator) and erase(first, last) are not described (end(), another string's iterator).
#include <string>
static int f() {
  std::string a(10, 'a'), b(100, 'b');
  a.erase(a.end());
  a.erase(b.begin() + 50);
  return (int)a.size();
}
int main() { return f(); }
