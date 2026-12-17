// The bytes of a local struct, its reference member bound to a local, are copied into memory the caller owns.
// EXIT: 3
// DIAG: may copy a local address
// ALL: 3
#include <cstring>
struct Ref { int &r; };
void f(Ref *out) {
  int n = 1;
  Ref w = {n};
  std::memcpy((void *)out, (const void *)&w, sizeof w);
}
