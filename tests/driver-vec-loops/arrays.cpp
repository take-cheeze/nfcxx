// Arrays of objects, and virtual functions, with -fno-rtti -fno-exceptions: the C++ runtime is not needed (run.sh)
#include <stddef.h>
struct A { virtual ~A() {} virtual int f() { return 1; } }; struct B : A { int f() override { return 2; } void operator delete(void *) {} };
struct M { int a, b; M() : a(1), b(2) {} ~M(); }; struct N { short x; N() : x(7) {} };
struct Holder { N n[5]; M m[3]; }; 
extern "C" int printf(const char *, ...); extern "C" void free(void *); extern "C" void *malloc(size_t);
void *operator new[](size_t n) { return malloc(n); } void operator delete[](void *p) noexcept { free(p); } void operator delete[](void *p, size_t) noexcept { free(p); }
void operator delete(void *p) noexcept { free(p); } void operator delete(void *p, size_t) noexcept { free(p); }
int cnt; M::~M() { cnt++; }
struct W { short v; W() : v(3) {} void *operator new[](size_t n) noexcept { return malloc(n); } void operator delete[](void *p) { free(p); } };
struct K { int v; K() : v(5) {} K(const K &o) : v(o.v + 1) {} ~K() { cnt += v; } };
struct Box { K k[3]; };
W *none(size_t n) { return new W[n]; }
int main() {
  { B b; A *a = &b; Holder h; W *w = new W[4]; printf("%d %d %d %d\n", a->f(), h.n[4].x, h.m[2].b, w[3].v); delete[] w; }
  printf("%d\n", cnt);
  { Box x; Box y = x; printf("%d %d\n", x.k[2].v, y.k[2].v); }
  K *k = new K[cnt];
  printf("%d\n", k[cnt - 1].v);
  delete[] k;
  printf("%d %d\n", cnt, none((size_t)-1 / 2) == nullptr);   // more than there is: the size does not wrap around
}
