// The loop starts at the second element.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
int f() {
  int a[4];
  for (int i = 1; i < 4; i++) a[i] = i;
  return a[0];
}
int main() { return f(); }
