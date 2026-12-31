// A function of the base that reaches the derived class's member through its `this` (a cast down) is outside the 12
// bytes its object is. It had no summary for that, so its callers were refused, not told that it leaves the member alone.
// Its summary now names the class it casts to, (write (struct "D")), which says that it writes the member
// (derived_view_ok.cpp; tail_padding_downcast_conflict.cpp is the caller that holds a borrow of the member).
// EXIT: 0
// ALL: 0
struct A { void *p; };
struct B : A {
  int x;
  void clear();
};
struct D : B {
  int y;
};
void B::clear() { static_cast<D *>(this)->y = 0; }
int main() {
  D d;
  d.p = 0;
  d.x = 1;
  d.y = 2;
  int &r = d.y;
  d.clear();
  return r;
}
