// A struct with a std::optional<std::string> member has no (borrow-layout ...) record from the front end, but the
// front end still states a contract for std::vector<Desc>::operator[] that names it. The checker used to reject the
// whole program as malformed ("unknown semantic layout"); it now leaves that callee without a contract, so the
// function that calls it is refused (exit 3), as any call without a contract is.
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
struct Desc {
  std::uint8_t idx = 0;
  std::optional<std::string> name;
};
int first(const std::vector<Desc> &v) { return v[0].idx; }
int main() {
  std::vector<Desc> v(2);
  return first(v);
}
