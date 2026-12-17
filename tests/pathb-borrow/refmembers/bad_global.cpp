// A local struct with a reference member bound to a local escapes through a global.
// EXIT: 3
// DIAG: may escape a local address
// ALL: 3
struct Ref { int &r; int get() const { return r; } };
Ref *g_ref;
void f() {
  int n = 1;
  Ref w = {n};
  g_ref = &w;
}
int main() { f(); return g_ref->get(); }
