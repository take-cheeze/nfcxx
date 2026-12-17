// A pointer parameter's struct is external, a local struct bound to a local is not: handing the local one to a function
// that keeps it is refused (the callee has no contract), and never read as external.
// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// ALL: 3
struct Ref { int &r; int get() const { return r; } };
Ref *g_keep;
void keep(Ref *w) { g_keep = w; }
int main() {
  int n = 1;
  Ref w = {n};
  keep(&w);
  return w.get();
}
