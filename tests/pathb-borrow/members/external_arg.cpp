// A function that stores its pointer argument into an external field takes that argument as external memory: summary
// inference makes it external, and its callers pass heap objects.
// EXIT: 0
// DIAG: (args (init (struct "Val")) (external (struct "Obj")))
// ALL: 0
struct Obj { int v; };
struct Val {
  unsigned char t;
  union { long i; [[nfcxx::external]] Obj *o; };
  static Val object(Obj *p) {
    Val v;
    v.t = 1;
    v.o = p;
    return v;
  }
};
int main() {
  Obj *p = new Obj{5};
  Val v = Val::object(p);
  int r = v.o->v;
  delete p;
  return r == 5 ? 0 : 1;
}
