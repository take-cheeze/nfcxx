// A derived class whose member lies in the tail padding of its non-POD base ("Tail padding of a base" in
// docs/notes/pathb-borrowck.md): sizeof(B) is 16 and its data 12 bytes, so D::y is at offset 12. Before, D had no layout
// and every function with a D parameter was left without a summary. A B reached through a pointer is its 12 bytes: the
// base constructor leaves y alone, a base method may be called while a reference to y is live, and a copy of the base
// subobject does not write y.
// EXIT: 0
// ALL: 0
struct B {
  void *p;
  int x;
  B() : p(0), x(1) {}
  B(const B &o) : p(o.p), x(o.x) {}
  void set(int v) { x = v; }
  int get() const { return x; }
};
struct D : B {
  int y;
  D() : y(3) {}
  D(const D &o) : B(o), y(o.y) {}
  int sum() const { return x + y; }
};
void assign(B *a, const B *b) { *a = *b; }
int &pick(D &d) { return d.y; }
int held(D &d) {
  int &r = d.y;
  d.set(5);
  r += 1;
  return r + d.get();
}
int main() {
  D d, e;
  e.set(7);
  pick(e) = 9;
  assign(&d, &e);
  D k = e;
  return held(d) + d.sum() + k.sum() - 9 - 9 - 16;
}
