// The mark goes by the storage's own type: a buffer of another type cast to the marked struct holds no external field,
// so a pointer loaded from it has unknown provenance (the member is a void pointer, which no held effect names). get() gets no
// summary, and its caller is refused.
// EXIT: 3
// DIAG: calls require lifetime/effect contracts
// ALL: 3
struct Obj { int v; };
struct Val { long t; [[nfcxx::external]] Obj *o; };
struct Raw { long t; void *p; };
int get(const Raw *r) { return reinterpret_cast<const Val *>(r)->o->v; }
int main() {
  Obj local = {3};
  Raw raw = {1, &local};
  return get(&raw);
}
