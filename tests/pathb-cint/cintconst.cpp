// constant evaluation of GCC's integer _Complex types; cintconst.out is what g++ prints
#include <cstdio>
typedef _Complex int ci; typedef _Complex unsigned char cuc; typedef _Complex short cs; typedef _Complex long cl; typedef _Complex double cd;
constexpr ci a = 3 + 4i, b{5, -6}, z{}; constexpr ci s = a * b - 2, q = a / b, n = -a, c = ~a; constexpr cuc u = 200 + 100i; constexpr cl w = u; constexpr cs h = (cs)(a * 30000);
constexpr int re = __real a, im = __imag(a * b), tr = __real(a * 5), bl = (a != 0) + (z != 0); constexpr cd d = (cd)a; constexpr double dr = __real d; constexpr ci fd = (ci)(cd)(2.5 + 3.5i);
constexpr ci pw(ci x, int k) { ci r = 1; while (k--) r *= x; return r; } constexpr ci p5 = pw(1 + 2i, 5);
constexpr int cnt(ci x) { int k = 0; while (x != 0) { x -= 1 + 1i; x++; x--; ++k; } return k; } static_assert(cnt(5 + 5i) == 5);
constexpr cuc mix(cuc x) { x += 3 + 255i; x++; return x; } constexpr cuc mx = mix(254 + 1i); constexpr _Complex float fm(_Complex float x) { x += 1.5 + 2.5i; return x; } constexpr _Complex float fx = fm(1);
struct S { ci x = 1i; ci arr[3] = {1, 2i}; constexpr ci sum() const { return x + arr[0] + arr[1] + arr[2]; } }; constexpr S st; constexpr ci ss = st.sum();
constexpr ci sr(ci x) { __real x = 7; return x; } constexpr bool e1 = a == 3 + 4i, e2 = a != b; static_assert(e1 && e2 && im == 2); static_assert(__real(a + 1) == 4); int arr[__imag a];
constexpr int uneg = __real(cuc)(ci)(-1);
#define P(e) { auto v = e; printf("%-8s %zu %g %g\n", #e, sizeof v, (double)__real__ v, (double)__imag__ v); }
int main() { P(a) P(b) P(z) P(s) P(q) P(n) P(c) P(u) P(w) P(h) P(d) P(fd) P(p5) P(mx) P(fx) P(ss) P(st.arr[1]) P(sr(5i)) printf("%d %d %d %d %g %zu %d\n", re, im, tr, bl, dr, sizeof arr / 4, uneg); }
