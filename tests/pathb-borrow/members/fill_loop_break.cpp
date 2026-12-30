// A break after the store leaves the loop before its last round: the array is not filled there.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
extern int g;
int g;
int f() {
  int a[4];
  for (int i = 0; i < 4; i++) { a[i] = i; if (g == i) break; }
  return a[3];
}
int main() { return f(); }
