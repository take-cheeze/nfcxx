// A struct with a pointer member, an [[nfcxx::external]] union member and a std::string gets a move constructor
// summary whose into effects name the plain pointer only: the external union pointer holds external memory only, so
// copying it needs no effect (and an into effect cannot name a union member). Every other pointer member still needs
// one, so a constructor that stores something else there has no summary.
// EXIT: 0
// DIAG: (into 0 0 (loaded 1 0 exact))
// ALL: 3
#include <string>
struct Obj { int v; };
struct Box {
  Obj *q;
  union { long i; [[nfcxx::external]] Obj *o; };
  std::string s;
  Box() : q(nullptr), i(0) {}
  Box(Box &&b) : q(b.q), i(b.i), s(static_cast<std::string &&>(b.s)) {}
};
int main() {
  Box a;
  a.i = 7;
  Box b(static_cast<Box &&>(a));
  return b.i == 7 ? 0 : 1;
}
