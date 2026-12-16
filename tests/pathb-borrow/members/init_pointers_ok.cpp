// A function returns a local object by value: a user move constructor stores the source's pointer in the caller's buffer
// (an into effect). The pointer was stored by the constructor the first call ran, which stores no address of its
// arguments (its contract is noescape), so it is memory that no local reaches and the store is accepted, instead of
// refused for a pointer of unknown provenance. Nothing may use the pointer: a dereference of it is still refused
// (calls/init_pointer_unknown.ir).
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 3
#include <cstdlib>
struct Buf {
  int *p;
  int n;
  Buf() : p(static_cast<int *>(std::malloc(16))), n(1) {}
  Buf(Buf &&o) : p(o.p), n(o.n) { o.p = nullptr; }
};
Buf make(int k) {
  Buf b;
  b.n = k;
  return b;
}
int main() {
  Buf b = make(3);
  return b.n == 3 ? 0 : 1;
}
