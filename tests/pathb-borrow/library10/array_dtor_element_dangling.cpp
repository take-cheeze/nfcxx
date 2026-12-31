// EXIT: 1
// DIAG: main: use-after-scope: a
// An element of the array, used after the array ended (and its elements were destroyed), is still reported.
struct S {
  int v;
  S() : v(1) {}
  ~S() { v = 0; }
};
int main() {
  int *q;
  {
    S a[2];
    q = &a[1].v;
  }
  return *q;
}
