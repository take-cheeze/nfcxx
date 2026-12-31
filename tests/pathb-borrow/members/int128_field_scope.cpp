// The pointer member of a struct with an __int128 member is still a pointer field of its layout: the local it pointed to ended,
// and the callee's read through it is reported.
// EXIT: 1
// DIAG: use-after-scope: x
// ALL: 1
struct Slot { long tag; __int128 off; int *p; };
int deref(const Slot &s) { return *s.p; }
int main() {
  Slot s;
  s.tag = 1;
  s.off = 2;
  { int x = 4; s.p = &x; }
  return deref(s);
}
