// The summary of a base's function that casts down and writes the derived class's member (tail_padding_downcast_ok.cpp) is a
// write of the derived object, not of the base's 12 bytes: a borrow of the member in the base's tail padding that is live
// across the call conflicts with it, where a function that stays in the base would leave it alone (tail_padding_ok.cpp).
// EXIT: 1
// DIAG: main: loan-conflict: d
// ALL: 1
struct A { void *p; };
struct B : A {
  int x;
  void clear();
};
struct D : B {
  int y;
};
void B::clear() { static_cast<D *>(this)->y = 0; }
int &pick(D &d) { return d.y; }
int main() {
  D d;
  d.p = 0;
  d.x = 1;
  d.y = 2;
  int &r = pick(d);
  d.clear();
  r += 1;
  return d.y;
}
