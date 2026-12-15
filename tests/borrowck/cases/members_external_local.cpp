// A local's address stored into an [[nfcxx::external]] field fails the build.
struct Obj { int v; };
struct Val { unsigned char t; [[nfcxx::external]] Obj *o; };
int main() {
  Obj local = {3};
  Val v;
  v.t = 1;
  v.o = &local;
  return v.o->v;
}
