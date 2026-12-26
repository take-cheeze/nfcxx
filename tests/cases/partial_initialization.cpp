// PATHB-ONLY: the rest of a partial initialization
// EXPECT: 0
// The members that an initializer leaves out are zero (a null pointer to data member is -1) wherever the object is: returned, an arm of ?:,
// an element of an array, a member, on the heap, in a loop. Each form is compared with one that names every member.
struct A { int a; int arr[4]; int b; };
struct W { A x; int n; A y; };
struct M { int A::*p; int n; int A::*q; };
struct N { int k; M m[2]; };
#define NI __attribute__((noinline))
NI void dirty() { volatile unsigned char b[4000]; for (int i = 0; i < 4000; i++) b[i] = 0x55; }
bool same(const A &x, const A &y) { for (int i = 0; i < 4; i++) if (x.arr[i] != y.arr[i]) return false; return x.a == y.a && x.b == y.b; }
bool same(const W &x, const W &y) { return same(x.x, y.x) && x.n == y.n && same(x.y, y.y); }
bool same(const M &x, const M &y) { return x.p == y.p && x.n == y.n && x.q == y.q; }
bool same(const N &x, const N &y) { return x.k == y.k && same(x.m[0], y.m[0]) && same(x.m[1], y.m[1]); }
template <class T> NI void spoil(T &x) { volatile char *q = (volatile char *)&x; for (unsigned k = 0; k < sizeof x; k++) q[k] = 0x33; }
int bad;
#define T(name, ty, full, ...) \
  NI ty r_##name(bool b, int v) { return __VA_ARGS__; } \
  NI void c_##name(bool b, int v, const ty &w) { for (int i = 0; i < 2; i++) { ty x = __VA_ARGS__; if (!same(x, w)) bad = __LINE__; spoil(x); } } \
  NI void t_##name(bool b, int v, const ty &w) { if (!same(ty(__VA_ARGS__), w)) bad = __LINE__; } \
  NI void h_##name(bool b, int v, const ty &w) { ty *p = new ty(__VA_ARGS__); if (!same(*p, w)) bad = __LINE__; delete p; } \
  NI void s_##name(bool b, int v, const ty &w) { ty x[2] = {__VA_ARGS__, __VA_ARGS__}; if (!same(x[0], w) || !same(x[1], w)) bad = __LINE__; } \
  NI void go_##name(bool b, int v) { \
    const ty w = full; \
    dirty(); if (!same(r_##name(b, v), w)) bad = __LINE__; \
    dirty(); c_##name(b, v, w); dirty(); t_##name(b, v, w); dirty(); h_##name(b, v, w); dirty(); s_##name(b, v, w); }
#define L(...) {__VA_ARGS__}
T(a1, A, L(v, {0, 0, 0, 0}, 0), A{v})
T(a2, A, L(v, {b ? 0 : v, 0, 0, 0}, 0), b ? A{v} : A{v, {v}})
T(a3, A, L(1, {v, 0, 0, 0}, 0), A{1, {v}})
T(a4, A, L(b ? 0 : v, {b ? 0 : v, 0, 0, 0}, b ? 0 : v), b ? A{} : A{v, {v}, v})
T(a5, A, L(v, {0, 0, 0, 0}, 0), (dirty(), A{v}))
T(w1, W, L({v, {0, 0, 0, 0}, 0}, v, {0, {0, 0, 0, 0}, 0}), W{{v}, v})
T(w2, W, L({1, {v, 0, 0, 0}, 0}, 5, {2, {v, 7, 0, 0}, 0}), W{A{1, {v}}, 5, A{2, {v, 7}}})
T(w3, W, L({v, {0, 0, 0, 0}, 0}, v, {v, {b ? 0 : 1, b ? 0 : v, 0, 0}, 0}), W{A{v}, v, b ? A{v} : A{v, {1, v}}})
T(m1, M, L(nullptr, 0, nullptr), M())
T(m2, M, L(&A::a, v, nullptr), M{&A::a, v})
T(m3, M, L(b ? &A::a : nullptr, b ? v : 0, nullptr), b ? M{&A::a, v} : M())
T(m4, M, L(b ? &A::b : nullptr, 4, nullptr), M{b ? &A::b : nullptr, 4})
T(n1, N, L(v, {{nullptr, 0, nullptr}, {nullptr, 0, nullptr}}), N{v})
T(n2, N, L(v, {{&A::b, v, nullptr}, {nullptr, 0, nullptr}}), N{v, {{&A::b, v}}})
T(n3, N, L(v, {{nullptr, 0, nullptr}, {nullptr, b ? v : 0, nullptr}}), b ? N{v, {{}, {nullptr, v}}} : N{v, {}})
int main() {
  for (int b = 0; b < 2; b++) {
    go_a1(b, 3); go_a2(b, 3); go_a3(b, 3); go_a4(b, 3); go_a5(b, 3); go_w1(b, 3); go_w2(b, 3); go_w3(b, 3);
    go_m1(b, 3); go_m2(b, 3); go_m3(b, 3); go_m4(b, 3); go_n1(b, 3); go_n2(b, 3); go_n3(b, 3);
  }
  return bad;
}
