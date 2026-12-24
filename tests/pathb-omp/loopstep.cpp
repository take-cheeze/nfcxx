// the steps of a loop: `i = i - 12 + 2`, `i = 1 - 6 + 7 + i`, calls and volatile variables; class iterators whose values have destructors
#include <cstdio>
#include <vector>
typedef std::vector<int>::iterator It;
struct C { int *p; C() : p(0) {} ~C() {} C(int *q) : p(q) {} C(const C &o) : p(o.p) {} C &operator=(const C &o) { p = o.p; return *this; }
  int &operator*() const { return *p; } C &operator++() { ++p; return *this; } C &operator+=(long n) { p += n; return *this; }
  C operator+(long n) const { return C(p + n); } C operator-(long n) const { return C(p - n); } long operator-(const C &o) const { return p - o.p; }
  bool operator<(const C &o) const { return p < o.p; } bool operator>(const C &o) const { return p > o.p; } bool operator>=(const C &o) const { return p >= o.p; } };
C operator+(long n, const C &o) { return o + n; }
int calls;
int three() { calls++; return 3; }
int at(int x) { return x; }
int at(It x) { return *x; }
int at(int *x) { return *x; }
int at(C x) { return *x; }
template <class T> void go(T b, T e) {
  int two = 2;
  T i;
  long s[6] = {};
#pragma omp parallel for reduction(+:s[0])
  for (T i = e + 9 - 10; i > b; i = i - 12 + 2) s[0] += at(i);
#pragma omp parallel for reduction(+:s[1]) private(i)
  for (i = b; i < e; i = 1 - 6 + 7 + i) s[1] += at(i);
#pragma omp parallel for reduction(+:s[2])
  for (T i = b; i < e; i = i + 9 - 8) s[2] += at(i);
#pragma omp parallel for reduction(+:s[3]) lastprivate(i)
  for (i = e - 1; i >= b; i = i - two) s[3] += at(i);
#pragma omp parallel for reduction(+:s[4])
  for (T i = b; i < e; i = i + two - 5 + two + two) s[4] += at(i);
#pragma omp parallel for reduction(+:s[5]) collapse(2)
  for (T i = b + 1; i < e; i = 2 + i)
    for (T j = b; j < b + 4; j = j - 1 + 3) s[5] += at(i) * at(j);
  std::printf("%ld %ld %ld %ld %ld %ld %d\n", s[0], s[1], s[2], s[3], s[4], s[5], (int)(i - b));
}
struct P { int n[50]; };
int main() {
  std::vector<int> v(50);
  for (int k = 0; k < 50; k++) v[k] = k;
  go<int>(0, 50);
  go<int *>(&v[0], &v[0] + 50);
  go<It>(v.begin(), v.end());
  go<C>(&v[0], &v[0] + 50);
  volatile int by = 7;
  volatile int top = 40;
  long s = 0;
#pragma omp parallel for reduction(+:s) collapse(2)
  for (int i = 0; i < top; i += by)
    for (int j = 0; j < 5; j += by) s += i;
  std::printf("%ld\n", s);
#pragma omp for
  for (int i = 1; i <= 20; i += three()) s += i;
  std::printf("%ld %d\n", s, calls > 0);
}
