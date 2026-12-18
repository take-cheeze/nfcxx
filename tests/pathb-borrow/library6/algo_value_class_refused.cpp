// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The value searched for is a std::string compared against scalars through a conversion: not a scalar, no contract.
#include <algorithm>
#include <vector>
struct W {
  operator int() const { return 7; }
};
static int f() {
  std::vector<int> v(3);
  return (int)std::count(v.begin(), v.end(), W());
}
int main() { return f(); }
