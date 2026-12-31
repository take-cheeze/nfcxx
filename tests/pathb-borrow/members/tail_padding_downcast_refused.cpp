// A function of the base that reaches the derived class's member through its `this` (a cast down) is outside the 12
// bytes its object is: it gets no summary, so its callers are refused, not told that it leaves the member alone.
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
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
