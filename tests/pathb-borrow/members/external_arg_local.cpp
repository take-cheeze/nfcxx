// Its callers cannot pass a local's address: the argument is external memory.
// EXIT: 3
// DIAG: external-only call argument may name local storage
// ALL: 3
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
  Obj local{5};
  Val v = Val::object(&local);
  return v.o->v == 5 ? 0 : 1;
}
