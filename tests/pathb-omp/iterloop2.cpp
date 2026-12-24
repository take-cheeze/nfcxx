// loops over class iterators: `ordered(n)` with `sink`, members of the object as the variable; `atomic` with temporaries in the index; default(...) on parallel masked
#include <cstdio>
#include <cstdlib>
template <typename T> struct It {
  typedef long difference_type;
  T *p; static int live;
  It () : p (0) { count (1); } It (T *q) : p (q) { count (1); } It (const It &o) : p (o.p) { count (1); } ~It () { count (-1); }
  static void count (int n) {
#pragma omp atomic
    live += n;
  }
  It &operator= (const It &o) { p = o.p; return *this; }
  It &operator++ () { ++p; return *this; }
  It &operator-- () { --p; return *this; }
  It &operator+= (long n) { p += n; return *this; }
  It &operator-= (long n) { p -= n; return *this; }
  It operator+ (long n) const { return It (p + n); }
  It operator- (long n) const { return It (p - n); }
  T &operator* () const { return *p; }
};
template <typename T> int It<T>::live;
template <typename T> bool operator< (const It<T> &a, const It<T> &b) { return a.p < b.p; }
template <typename T> bool operator<= (const It<T> &a, const It<T> &b) { return a.p <= b.p; }
template <typename T> bool operator> (const It<T> &a, const It<T> &b) { return a.p > b.p; }
template <typename T> long operator- (const It<T> &a, const It<T> &b) { return a.p - b.p; }
typedef It<int> I;
int v[64], seen[64 * 64], bad;

static void check (int at, int want) {
  int m;
#pragma omp atomic read
  m = seen[at];
  if (m != want) {
#pragma omp atomic
    bad++;
  }
}
void across (const I &a, const I &b, int n) {
  I i, j;
#pragma omp parallel for num_threads (4) ordered (2) schedule (static, 1) lastprivate (i)
  for (i = a; i < b; i += 2)
    for (int k = 0; k < n; k++) {
#pragma omp ordered depend (sink: i - 2, k + 1) depend (sink: i, k - 1)
      if (i > a && k + 1 < n) check (*(i - 2) * 64 + k + 1, 1);
      if (k > 0) check (*i * 64 + k - 1, 1);
#pragma omp atomic write
      seen[*(i + 0) * 64 + k] = 1;
#pragma omp ordered depend (source)
    }
  printf ("%d %ld\n", bad, i - a);
#pragma omp parallel for num_threads (3) ordered (3) collapse (2) schedule (dynamic, 1) private (j)
  for (i = b - 1; i > a; --i)
    for (j = a; j <= a + 3; ++j)
      for (I k = a; k < a + 4; k += 1) {
#pragma omp ordered doacross (sink: i + 1, j, k)
#pragma omp ordered doacross (sink: i, j - 1, k + 1)
        if (i < b - 1) check (*(i + 1) * 64 + *j * 8 + *k, 2);
        if (*j > 0 && *k < 3) check (*i * 64 + *(j - 1) * 8 + *(k + 1), 2);
#pragma omp atomic write
        seen[*(i - 0) * 64 + *(j - 0) * 8 + *k] = 2;
#pragma omp ordered doacross (source:)
      }
  printf ("%d\n", bad);
}
// the loops that `collapse` does not name set their variables also when the next one has no iterations
void empty (const I &a, const I &b, const I &c, const I &d, int e, int f) {
  I i, j; int n = 0;
#pragma omp parallel for num_threads (4) ordered (3) lastprivate (i, j) schedule (static, 1) reduction (+ : n)
  for (i = a; i < b; ++i)
    for (j = c; j < d; ++j)
      for (int l = e; l < f; l++) {
#pragma omp ordered depend (sink: i - 1, j, l)
        n += *i + *j + l;
#pragma omp ordered depend (source)
      }
  printf ("%d %d %d\n", *i, *j, n);
}
struct R { I r; };
struct V { I t; virtual ~V () {} };
template <typename Q> struct M : R, virtual V {
  Q a; int d[64];
  void run (const Q &x, const Q &y) {
    int w = 0;
    for (int i = 0; i < 64; i++) d[i] = 0;
#pragma omp parallel for num_threads (4) lastprivate (V::t)
    for (V::t = x; t < y - 32; t += 3) d[*V::t] |= 1;
    printf ("%d\n", *t);
#pragma omp parallel for num_threads (4) reduction (+ : w)
    for (a = x; M::a < y; a = a + 5) w += *M::a;
    printf ("%d\n", w);
#pragma omp parallel num_threads (3)
#pragma omp single
#pragma omp taskloop collapse (2)
    for (R::r = x; r < y - 60; R::r += 1)
      for (a = y - 1; M::a > y - 8; --a) d[*r * 8 + *a - 57] |= 2;
    for (int i = 0; i < 64; i++) printf ("%d", d[i]);
    printf ("\n");
  }
};
static void defaults (int n) {
  int x = 5, y = n, s = 0;
  I it (v + 7);
#pragma omp parallel masked default (firstprivate) num_threads (3) shared (s)
  { x++; y += x; ++it; s = x * 100 + y + *it; }
  printf ("%d %d %d %d\n", x, y, *it, s);
#pragma omp parallel master default (private) num_threads (3) shared (s, n)
  { x = 1; y = 2; s = x + y + n; }
  printf ("%d %d %d\n", x, y, s);
#pragma omp parallel masked taskloop default (firstprivate) num_threads (3) shared (s) grainsize (2)
  for (int i = 0; i < 10; i++) {
    x += i;
#pragma omp atomic
    s += y;
  }
  printf ("%d %d\n", x, s);
}
int main () {
  for (int i = 0; i < 64; i++) v[i] = i;
  {
    across (I (v), I (v + 9), 7);
    empty (I (v + 1), I (v + 4), I (v + 2), I (v + 5), 0, 3);
    empty (I (v + 1), I (v + 4), I (v + 2), I (v + 5), 3, 0);
    empty (I (v + 1), I (v + 4), I (v + 5), I (v + 2), 0, 3);
    M<I> m; m.run (I (v), I (v + 64));
    defaults (3);
  }
  printf ("live %d\n", I::live);
}
