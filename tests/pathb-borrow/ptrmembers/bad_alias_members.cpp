// Two members that point to the same local: the method writes through both.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Pair { int *a; int *b; void both() { *a = 1; *b = 2; } };
int main() {
  int x = 0;
  Pair p{&x, &x};
  p.both();
  return x;
}
