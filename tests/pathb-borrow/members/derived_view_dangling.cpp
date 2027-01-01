// A reference that a function returns into the class it casts its `this` down to (derived_view_ok.cpp) borrows the caller's
// object: used after the object's scope it is reported.
// EXIT: 1
// DIAG: main: inactive-loan: &_ZN6GetterI4ImplE3refEv#1
// ALL: 1
template <class D> struct Getter {
  int &ref() { return static_cast<D *>(this)->v; }
};
struct Impl : Getter<Impl> {
  int v;
};
int main() {
  int *p;
  {
    Impl i;
    i.v = 3;
    p = &i.ref();
  }
  return *p;
}
