// The summary of a function that casts its `this` down (derived_view_ok.cpp) requires what the body reads of the derived class:
// a caller whose member is unset is reported.
// EXIT: 1
// DIAG: main: uninitialized: i
// ALL: 1
template <class D> struct Getter {
  int get() const { return static_cast<const D *>(this)->v; }
};
struct Impl : Getter<Impl> {
  int w;
  int v;
};
int main() {
  Impl i;
  i.w = 1;
  return i.get();
}
