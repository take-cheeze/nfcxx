// EXPECT: 0
// A variable of a derived class passed by value to a parameter of its base class, when the base is at offset 0 and as large
// as the whole object (F::y is in the tail padding of E, which is not a POD of the ABI as it has a base). The front end
// then adjusts the lvalue instead of casting to the base, and Path B passed the argument as the derived class: an F's second
// eightbyte (a float and an int) goes in an integer register, an E's (a float) in an SSE one, so the callee read another
// value. The argument is an E now.
struct C { double d; };
struct E : C { float f; };
struct F : E { int y; };
struct A { long l; };
struct B : A { int x; };
struct D : B { int y; };
__attribute__((noinline)) static float ke(E e) { return e.f + (float)e.d; }
__attribute__((noinline)) static float ke2(int n, E a, E b) { return a.f - b.f + (float)(a.d + b.d) + (float)n; }
__attribute__((noinline)) static long kb(B b) { return b.l + b.x; }
static float through(F &f) { return ke(f); }
int main() {
  int bad = 0;
  F f; f.d = 1.0; f.f = 2.5f; f.y = 77;
  F g; g.d = 3.0; g.f = 4.5f; g.y = 99;
  D d; d.l = 40; d.x = 2; d.y = 5;
  if (ke(f) != 3.5f) bad |= 1;
  if (ke2(1, g, f) != 7.0f) bad |= 2;
  if (through(g) != 7.5f) bad |= 4;
  if (kb(d) != 42) bad |= 8;
  if (f.y != 77 || g.y != 99 || d.y != 5) bad |= 16;
  return bad;
}
