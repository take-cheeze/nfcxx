// A plain member of an optional-holding struct that was never written is still an uninitialized read.
// EXIT: 1
// DIAG: uninitialized
// ALL: 1
#include <cstring>
#include <optional>
#include <string>
#include <vector>
// S holds a std::optional<std::string>: its payload is a union under two base classes, a shape the frontend used to give no
// borrow layout (so every contract naming S, such as the vector<S> ones, was unusable). It has one now: the union is padding
// to the checker, the engaged flag and the plain member are fields.
struct S { int a; std::optional<std::string> o; };
int main() {
  alignas(S) char buf[sizeof(S)];
  S *p = reinterpret_cast<S *>(buf);
  return p->a;
}
