// A vector of structs that hold an optional string: construct, destroy, index and read a plain member.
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
int first(std::vector<S> &v) { return v[0].a; }
int main() {
  std::vector<S> v;
  v.resize(2);
  return first(v) + v[1].a;
}
