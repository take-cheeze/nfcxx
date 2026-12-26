// EXPECT: 0
// STDOUT: same
// NFCXX-FLAGS: --no_exceptions
// __attribute__((cleanup)) among destructors without exceptions.
#include <cstdio>
static void end(int *p) { printf("c%d ", *p); }
#define CU(n, v) int n __attribute__((cleanup(end))) = v
struct A { int v; A(int x) : v(x) { printf("+%d ", x); } ~A() { printf("-%d ", v); } };
static int order() { A a(1); CU(x, 2); A b(3); CU(y, 4); return x + y; }
static void scope() { { A a(1); CU(x, 2); A b(3); } printf("| "); { CU(x, 5); A b(6); } }
static int early(int k) { A a(1); CU(x, 2); if (k == 1) return 7; { A c(3); CU(z, 4); if (k == 2) return 8; if (k == 3) goto out;  } printf("m "); out: printf("o "); return 9; }
static void loop(int k) { for (int i = 0; i < 3; i++) { A a(10 + i); CU(x, 20 + i); if (i == k) continue; if (i == k + 1) break; printf("b%d ", i); } }
static void thr(int k) { CU(w, 1); A a(2); CU(x, 3);  A b(4); CU(y, 5);  }
static void sw(int k) { switch (k) { case 0: { A a(1); CU(x, 2); break; } default: { CU(x, 3); A a(4); break; } } }
#define TRY(e) e; puts("");
int main() { TRY(printf("=%d ", order())); TRY(scope()); for (int k = 0; k < 5; k++) TRY(printf("=%d ", early(k)));
  for (int k = -1; k < 3; k++) TRY(loop(k)); for (int k = 0; k < 3; k++) TRY(thr(k));  TRY(sw(0)); TRY(sw(1)); }
