// A constant-true loop test does not hide errors in the loop: the pointer to a local that escapes through the return
// inside `while (true)` is reported, and a return inside the loop still frees its locals.
// EXIT: 1
// DIAG: return-local-address
// ALL: 1
int *f(int n) {
  while (true) {
    int x = n;
    if (n > 3) return &x;
    n++;
  }
}
