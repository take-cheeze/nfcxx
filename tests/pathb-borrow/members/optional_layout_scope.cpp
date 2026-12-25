// An element reference outlives the vector of optional-holding structs: still reported.
// EXIT: 1
// DIAG: inactive-loan
// ALL: 1
#include <optional>
#include <string>
#include <vector>
// S holds a std::optional<std::string>: its payload is a union under two base classes, a shape the frontend used to give no
// borrow layout (so every contract naming S, such as the vector<S> ones, was unusable). It has one now: the union is padding
// to the checker, the engaged flag and the plain member are fields.
struct S { int a; std::optional<std::string> o; };
int main() {
  int *p;
  {
    std::vector<S> v;
    v.resize(1);
    p = &v[0].a;
  }
  return *p;
}
