// begin declare variant around templates, operators and members.
#include <stdio.h>
#include <omp.h>
namespace n1 {
template <class T> T f(T x) { return x; }
template <class T> T *f(T *x) { return x; }
template <class T, int N = 1> T z() { return N; }
template <class T> void e(T) {}
template <class T> struct Box { T v; };
int hit;
#pragma omp begin declare variant match(implementation={vendor(gnu)})
template <class T> T f(T x) { return x + 5; }
template <class T, int N = (2 > 1)> static T z() { return N + 2; }
template <class T> void e(T x) { hit += x; }
template <class T> struct Other { T g(T x) { return x; } };
template <typename T> inline T g(Box<T> b) { return b.v; }
#pragma omp end declare variant
template <class T> T g(Box<T> b) { return b.v * 0 - 1; }
static void t1() { int q = 13; e(60); e(40L); printf("%d %ld %d %d %d %d\n", f(1), f(2L), *f(&q), z<int>(), g(Box<int>{4}) , hit); }
}
namespace n2 {
struct A { int v; int operator()(int x) const { return x; } int operator[](int x) { return x; } int m(int x) { return x; } static int s(int x) { return x; } template <class T> T t(T x) { return x; }
#pragma omp begin declare variant match(implementation={vendor(gnu)})
 int operator()(int x) const { return x + v; }
 int operator[](int x) { return x + 8; }
 int m(int x) { return x + 9; }
 template <class T> T t(T x) { return x + 6; }
#pragma omp end declare variant
};
int operator+(A a, A b) { return a.v + b.v; }
int operator-(A a) { return a.v; }
namespace n { struct B { int v; }; template <class T> bool operator<<(T a, B b) { return false; } }
#pragma omp begin declare variant match(implementation={vendor(gnu)})
int operator+(A a, A b) { return a.v + b.v + 1; }
int operator-(A a) { return -a.v; }
namespace n { template <class T> bool operator<<(T a, B b) { return true; } }
#pragma omp end declare variant
static void t2() { A a{3}; int k = a(1); (void)k; printf("%d %d %d %d %d %d\n", A{1} + A{2}, -a, (int)(1 << n::B{1}), a[1], a.m(1), a.t(1)); printf("%d %d\n", k, A::s(1)); }
}
namespace n5 {
template <class T> T f(T x) { return x; }
#pragma omp begin declare variant match(construct={parallel})
template <class T> T f(T x) { return x + 1; }
#pragma omp end declare variant
#pragma omp begin declare variant match(construct={parallel, for})
template <class T> T f(T x) { return x + 2; }
#pragma omp end declare variant
template <class T> void run() { T a = f(T(1)), b = 0, c = 0;
#pragma omp parallel num_threads(1)
 { b = f(T(1));
#pragma omp for
 for (int i = 0; i < 1; i++) c = f(T(1)); }
 printf("%d %d %d", (int)a, (int)b, (int)c); }
static void t5() { run<int>(); int d, e;
#pragma omp parallel num_threads(1)
 { d = f((char)1);
#pragma omp for
 for (int i = 0; i < 1; i++) e = f((short)1); }
 printf(" | %d %d\n", d, e); }
}
int main() { n1::t1(); n2::t2(); n5::t5(); }
