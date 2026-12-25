// Bit-fields as items of clauses: the copies are bit-fields of the same width, and the other members keep their values.
#include <cstdio>
template <class T> struct S {
  T a : 12;
  int b;
  T c : 3;
  T sum;
  void show(const char *what) { printf("%s %d %d %d\n", what, (int)a, b, (int)c); }
  void run() {
#pragma omp parallel private(a) num_threads(2)
    {
      a = 5000;      // 904 in twelve bits
#pragma omp critical
      printf("private %d\n", (int)a);
    }
    show("private");
#pragma omp parallel firstprivate(a) num_threads(2)
    {
      a++;
#pragma omp critical
      printf("firstprivate %d\n", (int)a);
    }
#pragma omp parallel for lastprivate(a) num_threads(3)
    for (int i = 0; i < 30; i++) a = i;
    show("lastprivate");
#pragma omp parallel num_threads(3)
#pragma omp for lastprivate(a) firstprivate(a)
    for (int i = 0; i < 3; i++) a += i;
    show("both");
#pragma omp parallel reduction(+ : a) num_threads(4)
    a++;
    show("reduction");
#pragma omp simd linear(a : 2)
    for (int i = 0; i < 3; i++) a += 2;
    show("simd linear");
    int first = a;
#pragma omp parallel for linear(a : 2) num_threads(3)
    for (int i = 0; i < 30; i++) {
#pragma omp atomic
      b += i * 2 + first != (int)a;
      a += 2;
    }
    show("linear");
#pragma omp parallel sections lastprivate(a) num_threads(2)
    {
      a = 1;
#pragma omp section
      a = 2;
    }
    show("sections");
#pragma omp parallel num_threads(2) shared(a)
#pragma omp single
#pragma omp task firstprivate(a)
    {
      a += 7;
      b = (int)a;
    }
    show("task");
  }
};
struct U {      // linear without a step, in constructors
  int before : 3;
  int a : 12;
  int after : 3;
  U() : before(-2), a(0), after(1) {
#pragma omp for linear(a)
    for (int k = 0; k < 64; ++k) a++;
  }
};
struct P {
  int *p;
  P(int *q) : p(q) {
#pragma omp for simd linear(p)
    for (int k = 0; k < 64; ++k) p++;
  }
};
int main() {
  S<int> i{1, 2, 3, 0};
  i.run();
  S<unsigned> u{1, 2, 3, 0};
  u.run();
  S<long> l{1, 2, 3, 0};
  l.run();
  U w;
  static int x[64];
  printf("%d %d %d %d\n", w.before, w.a, w.after, (int)(P(x).p - x));
}
