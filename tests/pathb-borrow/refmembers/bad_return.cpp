// A struct with a reference member bound to a local, returned member: the reference outlives the local.
// EXIT: 1
// DIAG: return-local-address: n
// ALL: 1
struct Ref { int &r; int &get() { return r; } };
int &f() {
  int n = 1;
  Ref w = {n};
  return w.get();
}
int main() { return f(); }
