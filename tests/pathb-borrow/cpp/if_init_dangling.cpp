// EXIT: 1
// DIAG: use-after-scope: c
// It still ends with the if statement.
int if_init_dangling(int x) {
  int *p = &x;
  if (int c = x; c != 0) p = &c;
  return *p;
}
