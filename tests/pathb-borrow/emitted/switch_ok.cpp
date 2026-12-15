// A switch is checked: each case and the default are successors of the value, break leaves it, and fallthrough
// continues into the next case.
// EXIT: 0
// DIAG:
// ALL: 0
int pick(int k) {
  int r = 0;
  switch (k) {
  case 0: r = 10; break;
  case 1:
  case 2: r = 20; break;
  case 3: r = 1; [[fallthrough]];
  case 4: r += 2; break;
  default: r = 30;
  }
  return r;
}
int main() { return pick(1) == 20 ? 0 : 1; }
