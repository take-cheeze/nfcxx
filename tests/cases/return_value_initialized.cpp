// PATHB-ONLY: a zeroed returned temporary
// EXPECT: 0
// `return T();` of a class with no constructor of its own is all zeros (a null pointer to member is not): the temporary was returned as it was
struct plain { int a, b; };
struct member { int plain::*p; int n; };
struct date { unsigned short y; unsigned char m, d; date() noexcept = default; date(int a, int b, int c) : y(a), m(b), d(c) {} };
union both { int a; long b; };
struct table { int a[16]; };
template <class T, class... A> __attribute__((noinline)) T make(A &&...a) { return T(static_cast<A &&>(a)...); }
__attribute__((noinline)) plain direct() { return plain(); }
__attribute__((noinline)) void dirty() { volatile unsigned char b[4000]; for (int i = 0; i < 4000; i++) b[i] = 0x55; }
struct part { int a; int more[4]; int b; };
struct three { long x, y, z; };
int seven = 7;
__attribute__((noinline)) part some(int v) { return {v}; }
__attribute__((noinline)) three two_of(int v) { return {v, seven}; }
int main() {
  dirty(); part q = some(5); if (q.a != 5 || q.more[0] || q.more[3] || q.b) return 100;
  dirty(); three w = two_of(6); if (w.x != 6 || w.y != 7 || w.z) return 101;
  int bad = 0;
  dirty(); plain p = direct(); bad |= p.a || p.b;
  dirty(); p = make<plain>(); bad |= 2 * (p.a || p.b);
  dirty(); date d = make<date>(); bad |= 4 * (d.y || d.m || d.d);
  dirty(); both u = make<both>(); bad |= 8 * (u.b != 0);
  dirty(); table t = make<table>(); for (int x : t.a) if (x) bad |= 16;
  dirty(); member m = make<member>(); bad |= 32 * (m.p != nullptr || m.n);
  dirty(); d = make<date>(1, 2, 3); bad |= 64 * (d.y != 1 || d.d != 3);
  return bad;
}
