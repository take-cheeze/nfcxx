// A function that only returns a reference into the class it casts its `this` down to (derived_view_ok.cpp) reads nothing itself,
// and its summary is the address of an Impl with the result a borrow of the member. A caller whose object is the empty base
// alone has no such member: refused, where the reference would name bytes after the object.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Impl;
struct Getter {
  int &ref();
};
struct Impl : Getter {
  int w;
  int v;
};
int &Getter::ref() { return static_cast<Impl *>(this)->v; }
int of(Impl &i) { return i.ref(); }
int main() {
  Getter g;
  int &r = g.ref();
  r = 1;
  return r;
}
