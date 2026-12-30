// A goto into the body starts the count past the first element.
// EXIT: 1
// DIAG: uninitialized: a
// ALL: 1
extern int g;
int g;
int f() {
  int a[4];
  int i = 2;
  if (g) goto in;
  for (i = 0; i < 4; i++) {
  in:
    a[i] = i;
  }
  return a[0];
}
int main() { return f(); }
