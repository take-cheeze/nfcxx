// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The optional payload's default constructor marks the whole union initialized, but operator* and value() have no contract, so reading a disengaged optional is refused rather than accepted.
#include <optional>
static int f() {
  std::optional<int> o;
  return *o;
}
int main() { return f(); }
