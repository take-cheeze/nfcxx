// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// std::optional is not described: the frontend emits no borrow layout for it (its payload is a union under a base class),
// so a contract over the object cannot be stated. has_value, operator* and value_or are refused at the call.
#include <optional>
int main() {
  std::optional<int> o(5);
  return o.has_value() ? *o : 0;
}
