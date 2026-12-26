// EXPECT: 0
// STDOUT: same
// __attribute__((cleanup)): from the end of the variable's initialization on, on an object too, in templates, lambdas and statement expressions.
#include <cstdio>
struct A { int v; A(int x) : v(x) { if (x < 0) throw 9; printf("+%d ", x); } ~A() { printf("-%d ", v); } };
struct P { int v; P(int x) : v(x) { if (x < 0) throw 9; } };
static void end(int *p) { printf("c%d ", *p); }
static void enda(A *p) { printf("ca%d ", p->v); }
static void endr(A (*p)[2]) { printf("cr%d ", (*p)[1].v); }
static void endp(P *p) { printf("cp%d ", p->v); }
#define CU(f) __attribute__((cleanup(f)))
static int g(int k) { if (k < 0) throw 9; return k; }
static void obj(int k) { A z(1); A a CU(enda) = A(k); A q(5); g(k - 5); }
static void arr(int k) { A a[2] CU(endr) = {A(4), A(k)}; g(k - 5); }
static void plain(int k) { int x CU(end) = g(k); P p CU(endp)(k - 1); int y CU(end); y = 8; }
static void two(int k) { int x CU(end) = 1, y CU(end) = g(k), z CU(end) = 3; g(k - 1); (void)x; (void)y; (void)z; }
static int se(int k) { int r = ({ A a(1); int x CU(end) = 2; A b(3); g(k); x + 10; }); return r; }
template <class T> static T tm(T k) { A a(7); T x CU(end) = k; { T y CU(end) = k + 1; if (k == 3) return y; } g(k - 2); return x; }
static void lam(int k) { auto f = [&] { A a(1); int x CU(end) = 2; g(k); }; int y CU(end) = 3; f(); }
static void nx(int k) noexcept { A a(1); int x CU(end) = k; try { g(k); } catch (...) { printf("h "); } }
static int wh(int k) { int n = 0; while (n < 4) { A a(n); int x CU(end) = n + 50; ++n; for (int y CU(end) = 60; y < 62; y++) { if (k == n) goto out; if (y == 61) break; } if (n == 2) continue; } out: return n; }
static int cond(int k) { A a(1); int x CU(end) = 2; return k ? A(3).v : x; }
#define TRY(e) try { e; printf("ok\n"); } catch (int c) { printf("caught %d\n", c); }
int main() { for (int k = -1; k < 7; k += 3) { TRY(obj(k)); TRY(arr(k)); TRY(plain(k)); TRY(two(k)); }
 TRY(plain(0)); TRY(two(0)); TRY(two(1)); TRY(printf("=%d ", se(1))); TRY(se(-1)); for (int k = 1; k < 4; k++) TRY(printf("=%d ", tm(k)));
 TRY(lam(1)); TRY(lam(-1)); TRY(nx(1)); TRY(nx(-1)); for (int k = 0; k < 4; k++) TRY(printf("=%d ", wh(k))); TRY(cond(0)); TRY(cond(1)); }
