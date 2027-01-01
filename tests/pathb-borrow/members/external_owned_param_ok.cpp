// What stays accepted for an inferred external argument: a pointer that the caller was given itself, a global's address, the heap
// and null.
// EXIT: 0
// DIAG: (args (init (struct "V")) (external (struct "G")))
// ALL: 0
struct G { int x; };
struct V { [[nfcxx::external]] G *o; };
void set(V &v, G *g) { v.o = g; }
int use(G *g) {
  V v;
  set(v, g);
  return v.o->x;
}
G global;
int main() {
  global.x = 0;
  V n;
  set(n, nullptr);
  G *h = new G{0};
  V w;
  set(w, h);
  int r = w.o->x + use(&global);
  delete h;
  return r;
}
