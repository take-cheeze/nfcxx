// A store in an arm of an if is not made in every round.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
extern int g;
int g;
int f() {
  int a[4];
  for (int i = 0; i < 4; i++) { if (g != i) a[i] = i; }
  return a[3];
}
int main() { return f(); }
