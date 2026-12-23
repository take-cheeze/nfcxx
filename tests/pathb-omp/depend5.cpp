// depend with iterators in C++: in a template, over a vector, with a declared type.
#include <cstdio>
#include <vector>
template <class T> int run(std::vector<T> &v) {
  int bad = 0;
  const int n = (int)v.size();
#pragma omp parallel num_threads(3)
#pragma omp single
  {
    for (int i = 0; i < n; i++) {
#pragma omp task depend(out: v.data()[i]) shared(v)
      v[i] = (T)(i * 2);
    }
#pragma omp task depend(iterator(int i = 0:n), in: v.data()[i]) shared(v, bad)
    {
      T s = 0;
      for (int i = 0; i < n; i++) s += v[i];
      if (s != (T)(n * (n - 1))) bad++;
    }
#pragma omp task depend(iterator(T *p = &v[0]:&v[0] + n:3), out: *p) shared(v)
    for (int i = 0; i < n; i += 3) v[i] += 1;
#pragma omp taskwait
  }
  return bad;
}
int main() {
  std::vector<long> a(20);
  std::vector<double> b(7);
  int bad = run(a) + run(b);
  std::printf("%d %ld %g\n", bad, a[18], b[6]);
}
