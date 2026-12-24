/* GCC's nested functions in C (docs/notes/pathb-nested.md); nested.out is what gcc -O1 prints (at -O0 its `stable` returns the address of a trampoline in a frame that is gone). */
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
struct S { long a[5]; };
struct P { double x; int y; };
typedef int (*cmp)(const void *, const void *);
static int apply(int (*f)(int), int x) { return f(x); }
static struct S sap(struct S (*f)(struct S, int, double), struct S s) { return f(s, 3, 1.5); }
int fact(int n) { int depth = 0; int f(int k) { depth++; return k < 2 ? 1 : k * f(k - 1); } int r = f(n); return r * 100 + depth; }
int deep(int n)
{
  int a = 1;
  int l1(int x) {
    int b = 10;
    int l2(int y) { int c = 100; int l3(int z) { a++; b++; return a + b + c + z + n; } return apply(l3, y) + l3(y); }
    return l2(x) + b;
  }
  return l1(5) + a;
}
int sibling(int n) { int k = 2; int s1(int x) { return x * k; } int s2(int x) { return s1(x) + apply(s1, x); } k = 3; return s2(n); }
int byval(struct S s, struct P p) {
  struct S g(struct S q, int i, double d) { q.a[1] += s.a[2] + i + (long)(d * p.x); return q; }
  struct S r = sap(g, s); struct S r2 = g(r, 1, 2.0); return r.a[1] * 1000 + r2.a[1]; }
#ifdef __x86_64__
typedef long double wide;
#else
typedef double wide;      /* Path B has no long double on arm64 */
#endif
wide ld(wide z) { wide h(wide v) { return v * z; } return h(3.0) + h(1.5); }
int stat(void) { static int c; int inc(void) { static int d = 5; return ++c + d++; } inc(); return apply((int (*)(int))inc, 0) + c; }
int va(int n) { int k = 4; int f(int m, ...) { __builtin_va_list ap; __builtin_va_start(ap, m); int t = k; while (m--) t += __builtin_va_arg(ap, int); __builtin_va_end(ap); return t; } return f(n, 1, 2, 3); }
int blk(int v) { int r = 0; switch (v) { int f(int x) { return x + v; } case 0: r = 7; break; case 1: r = f(4); } return r; }
void *thr(void *p) { return (void *)(long)apply(*(int (**)(int))p, 9); }
int threads(void) { int k = 11; int f(int x) { return x * k; } int (*p)(int) = f; pthread_t t; void *r; pthread_create(&t, 0, thr, &p); pthread_join(t, &r); return (int)(long)r; }
int sx(int n) { return ({ int q = n + 1; int f(void) { return q * n; } f(); }) + ({ int f(void) { return 1; } f(); }); }
cmp stable(void) { int c(const void *a, const void *b) { return *(int *)a - *(int *)b; } return c; }
int many(int a, int b, int c, int d, int e, int f, int g, int h) { int z = 5;
  int in(int a, int b, int c, int d, int e, int f, int g, double q, int h) { return a - b + c - d + e - f + g * h + z + (int)q; }
  int (*p)(int, int, int, int, int, int, int, double, int) = in; return p(a, b, c, d, e, f, g, 2.5, h) * 100 + in(h, g, f, e, d, c, b, 1.0, a); }
int mutual(int n) { int k = 2; auto int odd(int); int even(int i) { return i == 0 ? k : odd(i - 1) + 1; } int odd(int i) { return i == 0 ? 0 : even(i - 1) + k; } return even(n); }
int named(int x) { return 100 + x; }
int scopes(void) { extern int named(int); int r = named(1); { int named(int x) { return x; } r += named(1);
  { auto int named(int); r += named(3); int named(int x) { return 2 * x + r; } r += named(1); } } return r + named(2); }
int old(int n) { int f(a, b) int a; char b; { return a * n + b; } return f(3, 4); }
int vla(int n) { int a[n][3], b[n]; int g(int i) { return a[i][2] + b[i]; } for (int i = 0; i < n; i++) a[i][2] = i, b[i] = 10 * i; return g(1) + g(n - 1); }
int main(void)
{
  int rev = 1, calls = 0;
  int by(const void *a, const void *b) { calls++; int d = *(const int *)a - *(const int *)b; return rev ? -d : d; }
  int v[] = { 3, 1, 4, 1, 5, 9, 2, 6 };
  qsort(v, 8, sizeof *v, by); for (int i = 0; i < 8; i++) printf("%d ", v[i]);
  rev = 0; qsort(v, 8, sizeof *v, by); for (int i = 0; i < 8; i++) printf("%d ", v[i]); printf("%d\n", calls > 0);
  qsort(v, 8, sizeof *v, stable()); printf("%d\n", v[7]);
  printf("%d %d %d %d\n", fact(6), deep(7), sibling(5), 4);
  printf("%d %f %d %d\n", byval((struct S){{1, 2, 3, 4, 5}}, (struct P){2.5, 1}), (double)ld(2.0), stat(), va(3));
  printf("%d %d %d %d %d\n", blk(0), blk(1), threads(), sx(3), many(1, 2, 3, 4, 5, 6, 7, 8));
  printf("%d %d %d %d %d\n", mutual(5), mutual(6), scopes(), old(6), vla(4));
  return 0;
}
