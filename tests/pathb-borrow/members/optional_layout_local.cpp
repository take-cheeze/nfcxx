// A local S built by aggregate initialization with an empty optional, and the layout-carrying optional<int>.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 3
#include <optional>
#include <string>
#include <vector>
// S holds a std::optional<std::string>: its payload is a union under two base classes, a shape the frontend used to give no
// borrow layout (so every contract naming S, such as the vector<S> ones, was unusable). It has one now: the union is padding
// to the checker, the engaged flag and the plain member are fields.
struct S { int a; std::optional<std::string> o; };
int main() {
  S s{1, std::nullopt};
  std::optional<int> n;
  return s.a;
}
