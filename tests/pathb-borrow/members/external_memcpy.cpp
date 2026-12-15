// Bytes copied by memcpy may hold any pointer, a local's here: a byte write over an external field is refused.
// EXIT: 3
// DIAG: counted write over an external field or a reference member
// ALL: 3
#include <string.h>
struct Obj { int v; };
struct Val { long t; [[nfcxx::external]] Obj *o; };
struct Raw { long t; Obj *p; };
int main() {
  Obj local = {3};
  Raw raw = {1, &local};
  Val v;
  memcpy(&v, &raw, sizeof v);
  return v.o->v;
}
