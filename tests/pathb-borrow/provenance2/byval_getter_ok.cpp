// A getter of a pointer a by-value argument holds: the summary is (loaded 0 0), and the caller's pointer comes back, so a use
// inside the pointee's scope is fine.
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct Cur { int *p; };
int *get(Cur c) { return c.p; }
int main() {
  int x = 1;
  Cur c{&x};
  return *get(c) - 1;
}
