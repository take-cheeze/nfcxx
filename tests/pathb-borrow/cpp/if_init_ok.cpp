// EXIT: 0
// DIAG: ok: local lifetime checks passed
// An if or switch init-statement's variable lives through the condition and every branch.
struct D { int v; };
int pick(int x) {
  if (int c = x * 2; c != 0) return c; else return c + 1;
}
int pick_d(int x) {
  if (D d = {x}; d.v > 0) return d.v;
  return 0;
}
int sel(int x) {
  switch (int c = x + 1; c) {
    case 1: return c;
    default: return c * 2;
  }
}
