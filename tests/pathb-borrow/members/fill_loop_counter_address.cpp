// The address of the counter is taken: a store through it may move the counter.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
int f() {
  int a[4];
  int i;
  int *p = &i;
  for (i = 0; i < 4; i++) { a[i] = i; *p = *p + 1; }
  return a[1];
}
int main() { return f(); }
