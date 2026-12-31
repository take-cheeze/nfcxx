// The accepted twin of tail_padding_uninit.cpp: the member in the tail padding is stored after the base is initialized,
// and the base's initialization neither needs it set before nor unsets it after.
// EXIT: 0
// ALL: 0
struct A { void *p; };
struct B : A {
  int x;
  void init() { p = 0; x = 1; }
};
struct D : B {
  int y;
};
int get(const D &d) { return d.y; }
int main() {
  D d;
  d.y = 1;
  d.init();
  return get(d) - 1;
}
