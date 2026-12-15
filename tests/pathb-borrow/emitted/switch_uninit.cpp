// A switch without a default may skip every case: a local set only in the cases is uninitialized after it.
// EXIT: 1
// DIAG: uninitialized: r
// ALL: 1
int pick(int k) {
  int r;
  switch (k) {
  case 0: r = 10; break;
  case 1: r = 20; break;
  }
  return r;
}
int main() { return pick(1) == 20 ? 0 : 1; }
