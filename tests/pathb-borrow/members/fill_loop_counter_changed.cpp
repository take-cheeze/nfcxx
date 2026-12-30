// The body changes the counter too, so a round does not stand for one element.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
int f() {
  int a[4];
  for (int i = 0; i < 4; i++) { a[i] = i; i++; }
  return a[1];
}
int main() { return f(); }
