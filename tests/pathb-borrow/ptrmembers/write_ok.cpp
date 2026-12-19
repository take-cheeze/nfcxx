// A method writes what a pointer member points to: (held 0 0 write) beside a read of the object itself. Distinct pointees are
// accepted, and the callee's write is visible to the caller afterwards.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 0
struct Box {
  int *p;
  long n;
  void set(int v) { *p = v; }
  int get() const { return *p; }
};
struct Pair {
  int *a;
  int *b;
  void both() { *a = 1; *b = 2; }
};
int main() {
  int x = 1, y = 2, z = 3;
  Box bx{&x, 1};
  bx.set(4);
  Pair pr{&y, &z};
  pr.both();
  return x + y + z + bx.get();
}
