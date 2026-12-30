// The element stored is not the one the counter names.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
int f() {
  int a[4];
  for (int i = 0; i < 4; i++) a[i / 2] = i;
  return a[3];
}
int main() { return f(); }
