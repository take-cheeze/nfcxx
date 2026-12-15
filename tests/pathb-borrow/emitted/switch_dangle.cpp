// A pointer to a local of a case's block, used after the switch, dangles.
// EXIT: 1
// DIAG: use-after-scope: x
// ALL: 1
int pick(int k) {
  int y = 0;
  int *p = &y;
  switch (k) {
  case 0: { int x = 5; p = &x; break; }
  default: break;
  }
  return *p;
}
int main() { return pick(1); }
