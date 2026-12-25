/* GCC's integer _Complex types in C: docs/notes/pathb-cint.md. cint.out is what gcc prints. */
#include <stdio.h>
#include <stdarg.h>
typedef _Complex int ci; typedef _Complex unsigned char cuc; typedef _Complex signed char csc; typedef _Complex short cs;
typedef _Complex long cl; typedef unsigned long _Complex cul; typedef _Complex double cd; typedef long _Complex long int cll;
#define P(e) do { __typeof__(e) v = (e); printf("%-34s %zu: %lld %lld\n", #e, sizeof(v), (long long)__real v, (long long)__imag v); } while (0)
ci g1 = 3 + 4i; ci g2 = 7; cul g3 = 0xffffffffffffffffUL + 5i; cs g4 = 70000 - 2i; cd g5 = 3 + 4i; ci g6 = (ci)(2.9 + 3.9i); ci arr[3] = {1i, 2, 3 + 1i};
struct S { char c; ci z; csc k; } gs = {1, 5 + 6i, -3 - 2i};
static int cnt; ci *side(ci *p) { cnt++; return p; }
__attribute__((noinline)) ci add(ci a, ci b) { return a + b; }
__attribute__((noinline)) cl addl(cl a, cl b) { return a * b; }
__attribute__((noinline)) csc addc(csc a, csc b) { return a * b; }
__attribute__((noinline)) cs adds(int k, cs a, double d, cs b) { return a - b * (short)k + (int)d; }
ci va(int n, ...) { va_list ap; va_start(ap, n); ci r = 0; while (n--) r += va_arg(ap, ci); va_end(ap); return r; }
#define T(t,a,b,c,d) { volatile _Complex t x, y; __real x=a; __imag x=b; __real y=c; __imag y=d; _Complex t q = x/y; printf("%s (%d,%d)/(%d,%d) = %lld,%lld\n",#t,a,b,c,d,(long long)__real q,(long long)__imag q); }
static void divisions(void){ T(int,7,9,2,3) T(int,70,-90,3,2) T(int,70,-90,5,0) T(int,70,-90,0,7) T(signed char,100,-90,-128,7) T(unsigned char,200,90,3,17)
 T(unsigned,7,9,2,3) T(short,7000,9,20,-30) T(long,7000,900,-20,-30)
 _Complex int s=(7+9i)/(2+3i); printf("%d %d\n",__real s,__imag s);
 printf("%zu %zu %zu\n",sizeof(1i),sizeof((_Complex char)1+(_Complex char)1i),sizeof((_Complex char)1i+1)); 
 printf("%zu %zu %zu\n",sizeof(-(_Complex char)1i),sizeof(~(_Complex short)1i),sizeof((_Complex short)1+(_Complex char)1i));
}
int main(void) {
  divisions();
  volatile ci a = 5 - 7i, b = -2 + 3i; volatile cuc u = 200 + 100i, w = 3 + 250i; volatile csc s = 100 - 90i, t = -128 + 7i;
  volatile cd d = 2.75 - 3.5i; volatile int k = 6; volatile double f = 2.9; volatile cul ul = 1 + 2i; volatile cl sl = -4 + 3i;
  P(g1); P(g2); P(g3); P(g4); P(g5); P(g6); P(arr[0]); P(arr[1]); P(arr[2]); P(gs.z); P(gs.k);
  P(a + b); P(a - b); P(a * b); P(a / b); P(-a); P(~a); P(+a); P(a + k); P(k * a); P(a / k); P(k / b); P(a + 1i); P(a * 2i);
  P(u + w); P(u * w); P(u / w); P(-u); P(s * t); P(s / t); P(u + s); P(u + k); P(ul + sl); P(ul / sl); P(ul * k); P(a * ul); P(a + sl);
  P(a + d); P(a * f); P(d / a); P((ci)d); P((cd)a); P((ci)f); P((cuc)a); P((ci)u); P((cl)u); P((cul)s); P(1ui); P(0x10i); P(4li); P(4ulli); P(017i); P(0i); P(5j); P(4000000000i);
  P(2 + 3i - 1); P((7 + 9i) / (2 + 3i)); P((70 - 90i) / (0 + 7i)); P(~(1 + 2i)); P(-(1 + 2i)); P((csc)(300 + 200i)); P((3 + 4i) * 2.0);
  printf("%d %d %d %d\n", a == b, a != b, a == 5 - 7i, (3 + 4i) == (3 + 4i));
  ci x = a; P(x++); P(x); P(++x); P(x--); P(--x); x += 3; P(x); x *= 2 + 1i; P(x); x -= 1i; P(x); x /= 2; P(x); x = 9; P(x); __real__ x = 8; __imag__ x += 5; P(x);
  cuc y = 254 + 1i; y++; y++; P(y); y += 3 + 255i; P(y); *side(&x) += 1; (*side(&x))++; ++*side(&x); P(x); printf("%d\n", cnt);
  if (x) puts("t"); if (!(x - x)) puts("z"); puts((x && 0i) ? "y" : "n"); while (x != 0) { x = 0; } printf("%d\n", !x);
  P(add(a, b)); P(addl(a, b)); P(addc(s, t)); P(adds(3, 5 + 6i, 2.5, 7 - 8i)); P(va(3, 1 + 1i, (ci)a, (ci)b)); P(k ? a : b); P((a, b));
  double dd = __real__ a; long ll = __imag__ sl; printf("%g %ld %zu %zu\n", dd, ll, sizeof(struct S), __alignof__(cs));
  struct S q = {2, a, u + 1i}; q.z += q.k; P(q.z); P(q.k); static ci st = 1i * 1i; P(st); ci loc[4] = {a, 1}; P(loc[0]); P(loc[1]); P(loc[3]);
  return 0;
}
