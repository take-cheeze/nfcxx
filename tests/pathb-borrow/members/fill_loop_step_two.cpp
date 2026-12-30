// The step is two: every other element is stored.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
int f() {
  int a[4];
  for (int i = 0; i < 4; i += 2) a[i] = i;
  return a[1];
}
int main() { return f(); }
