// A pointer into an ended scope is still dangling when it is subtracted and then dereferenced.
// EXIT: 1
// DIAG: use-after-scope: xs
// ALL: 1
int f() {
  const int *p;
  long n;
  {
    int xs[4] = {1, 2, 3, 4};
    p = &xs[1];
    n = p - &xs[0];
  }
  return (int)n + *p;
}
int main() { return f(); }
