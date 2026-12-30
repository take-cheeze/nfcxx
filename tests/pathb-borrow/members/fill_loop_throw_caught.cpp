// A throw in the body that the function catches leaves the loop early.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
extern int g;
int g;
static void may(int i) { if (g == i) throw 1; }
int f() {
  int a[4];
  try {
    for (int i = 0; i < 4; i++) { may(i); a[i] = i; }
  } catch (int) {
  }
  return a[3];
}
int main() { return f(); }
