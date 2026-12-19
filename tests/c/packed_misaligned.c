// EXPECT: 42
// Members of packed structs off their natural alignment: loads, stores, compound assignment, copies and initializers,
// which a strict-alignment target (csky) does byte by byte
#include <stdint.h>
#include <string.h>
struct __attribute__((packed)) I { uint8_t x; uint32_t y; float f; double g; };
struct __attribute__((packed)) O { char c; struct I in; uint16_t arr[3]; struct I a[2]; uint32_t *ptr; int16_t s; long long ll; };
#pragma pack(1)
struct Q { char c; int i; };
#pragma pack()
static volatile int idx = 1;
__attribute__((noinline)) void fill(struct O *o, int i) {
  o->c = 1; o->in.x = 2; o->in.y = 0x11223344; o->in.f = 1.5f; o->in.g = 2.25;
  o->arr[i] = 0x5566; o->a[i].y = 0x778899aa; o->a[i].f = -3.5f; o->a[i].g = 1e10;
  o->s = -2; o->s++; o->s += 7; o->ll = -5; o->ll *= 3; o->in.y += 1; o->in.f *= 2;
}
int main(void) {
  struct O o, p; memset(&o, 0, sizeof o);
  fill(&o, idx);
  p = o;
  struct I ii = { 3, 0x01020304, 4.5f, 8.5 };
  struct I jj = ii;
  struct Q q[3] = {{1, 100}, {2, 200}, {3, 300}};
  struct Q *qp = &q[idx];
  qp->i += 5;
  if (p.in.x != 2 || p.in.y != 0x11223345 || p.in.f != 3.0f || p.in.g != 2.25 || p.arr[1] != 0x5566) return 1;
  if (p.a[1].y != 0x778899aa || p.a[1].f != -3.5f || p.a[1].g != 1e10 || p.s != 6 || p.ll != -15) return 2;
  if (jj.x != 3 || jj.y != 0x01020304 || jj.f != 4.5f || jj.g != 8.5 || qp->i != 205 || q[2].i != 300) return 3;
  return 42;
}
