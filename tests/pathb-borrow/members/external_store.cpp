// A local's address stored into an external field is an error: its pointers are taken as external memory.
// EXIT: 1
// DIAG: external-field: v[8]
// ALL: 1
struct Obj { int v; };
struct Val {
  unsigned char t;
  [[nfcxx::external]] Obj *o;
};
int main() {
  Obj local = {3};
  Val v;
  v.t = 1;
  v.o = &local;
  return v.o->v;
}
