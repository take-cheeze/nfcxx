// A pointer field marked [[nfcxx::external]] holds external memory only (a heap object here): a pointer loaded from it,
// also through an argument, is external, so a method returning it gets a summary.
// EXIT: 0
// DIAG: (returns (ptr (struct "Obj")) (external))
// ALL: 0
struct Obj { int v; };
struct Val {
  unsigned char t;
  union { long i; [[nfcxx::external]] Obj *o; };
  Obj *obj() const { return o; }
  int get() const { return t ? o->v : (int)i; }
};
int main() {
  Val v;
  v.t = 1;
  v.o = new Obj{5};
  int r = v.get() + v.obj()->v;
  delete v.obj();
  return r == 10 ? 0 : 1;
}
