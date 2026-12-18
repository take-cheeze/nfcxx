// EXIT: 1
// DIAG: uninitialized
// A first-party function over `const char (&)[4]` is now summarised (a read of the array), so an uninitialized local array is reported.
static int first(const char (&a)[4]) { return a[0]; }
static int f() {
  char b[4];
  return first(b);
}
int main() { return f(); }
