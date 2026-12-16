// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// std::optional has a borrow layout (its payload is a union, whose bytes are padding to the checker, beside the engaged
// flag), but no contract: has_value, operator* and value_or are refused at the call, so reading a payload is never
// claimed safe (members/optional_layout_*.cpp cover what the layout alone allows).
#include <optional>
int main() {
  std::optional<int> o(5);
  return o.has_value() ? *o : 0;
}
