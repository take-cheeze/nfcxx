// EXPECT: 42
// packed structs passed and returned by value
#include <stdint.h>
struct __attribute__((packed)) A { uint8_t c; uint32_t v; uint16_t s; };
struct __attribute__((packed)) B { uint8_t c; uint32_t v; };
struct __attribute__((packed)) D { char x; double d; float f; long long l; };
__attribute__((noinline)) struct A mk(int k) { struct A a = { (uint8_t)k, k * 1000u, (uint16_t)(k + 7) }; return a; }
__attribute__((noinline)) unsigned take(struct A a, struct B b, int z, struct A c) { return a.c + a.v + a.s + b.c + b.v + z + c.v; }
__attribute__((noinline)) struct D mkd(int k) { struct D d = { (char)k, k * 1.5, k * 2.5f, k * 100000LL }; return d; }
__attribute__((noinline)) int taked(struct D d) { return (int)(d.x + d.d + d.f + d.l); }
int main(void) {
  struct A a = mk(3), c = mk(9); struct B b = { 1, 500 }; struct D d = mkd(4);
  if (a.v != 3000 || a.s != 10 || c.v != 9000 || take(a, b, 11, c) != 12525 || taked(d) != 400020) return 1;
  return 42;
}
