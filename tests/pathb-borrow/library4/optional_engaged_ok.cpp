// EXIT: 0
// std::optional's engaged flag: has_value() and operator bool read it through the empty base _Optional_base_impl (address only), on an
// optional the function received and on a local one whose payload is trivially destructible.
#include <optional>
#include <string>
int optional_flags(const std::optional<std::string> &p, const std::optional<long> &q) {
  std::optional<int> n;
  int r = 0;
  if (n.has_value()) r++;
  if (p.has_value()) r += 2;
  if (!p) r += 3;
  if (q) r += 4;
  return r;
}
int main() { return 0; }
