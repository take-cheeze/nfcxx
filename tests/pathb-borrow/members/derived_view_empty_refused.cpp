// The same for an empty base (derived_view_base_refused.cpp): an object of the empty class alone is one byte, and the function
// that casts its `this` down reads four. Refused.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Impl;
struct Getter {
  int get() const;
};
struct Impl : Getter {
  int v;
};
int Getter::get() const { return static_cast<const Impl *>(this)->v; }
int of(const Impl &i) { return i.get(); }
int main() {
  Getter g;
  return g.get();
}
