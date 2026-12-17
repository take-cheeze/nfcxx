// The struct outlives the local its reference member is bound to.
// EXIT: 1
// DIAG: use-after-scope: n
// ALL: 1
struct Ref { int &r; int get() const { return r; } };
int main() {
  int *q;
  {
    int n = 1;
    q = &n;
  }
  Ref w = {*q};
  return w.get();
}
