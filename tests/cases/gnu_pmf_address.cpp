// PATHB-ONLY: the address of a virtual function
// EXPECT: 0
// GNU's cast of a constant pointer to member function with no object is the address of that function, a virtual one too; with an object
// it is the function that a call would run. libstdc++'s std::time_get::get, and so std::get_time, compares the two.
struct B { virtual int f() const { return 1; } int g() const { return 2; } virtual ~B() {}
  bool own() const { return (void *)(this->*(&B::f)) == (void *)(&B::f); } };
struct D : B { int f() const override { return 3; } };
template <class T> struct T1 { virtual int h() const { return 5; } bool own() const { return (void *)(this->*(&T1::h)) == (void *)(&T1::h); } };
struct U : T1<int> { int h() const override { return 6; } };
typedef int (*F)(const B *);
int main() {
  B b; D d; T1<int> t; U u;
  F f = (F)(&B::f), g = (F)(&B::g), h = (F)&D::f, i = (F)(d.*(&B::f)), j = (F)(d.*(&B::g));
  if (f(&b) != 1 || f(&d) != 1 || g(&b) != 2 || h(&d) != 3 || i(&d) != 3 || j(&d) != 2) return 1;
  return b.own() && !d.own() && t.own() && !u.own() ? 0 : 2;
}
