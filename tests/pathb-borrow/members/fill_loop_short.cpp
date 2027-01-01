// A loop over the first two elements leaves the others unset.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
int f() {
  int a[4];
  for (int i = 0; i < 2; i++) a[i] = i;
  return a[2];
}
int main() { return f(); }
