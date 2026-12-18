// EXIT: 3
// DIAG: contracted calls require direct function symbols
// A name that merely contains the text of the anonymous namespace is an open class (only a namespace component counts).
struct _GLOBAL__N_1Open {
  virtual int get() { return 1; }
  virtual ~_GLOBAL__N_1Open() {}
};
int call(_GLOBAL__N_1Open *o) { return o->get(); }
[[nfcxx::unchecked]] int main() { _GLOBAL__N_1Open o; return call(&o); }
