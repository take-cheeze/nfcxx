// scan: objects of classes in the parts of the loop's body.
#include <cstdio>
#include <string>
#include <vector>
template <class T> T run(const std::vector<std::string> &v, std::vector<T> &out) {
  T s = T();
#pragma omp parallel for num_threads(3) reduction(inscan, + : s)
  for (int i = 0; i < (int)v.size(); i++) {
    std::string t = v[i] + "ab";
    const std::string &r = t;
    s += (T)r.size();
#pragma omp scan inclusive(s)
    std::string t2(i % 3, 'x');
    out[i] = s + (T)t2.size();
  }
  return s;
}
int main() {
  std::vector<std::string> v;
  for (int i = 0; i < 40; i++) v.push_back(std::string(i, 'c'));
  std::vector<long> a(40);
  std::vector<double> b(40);
  long x = run(v, a);
  double y = run(v, b);
  std::printf("%ld %ld %ld %g %g\n", x, a[0], a[39], y, b[20]);
  int s = 0, e[30];
#pragma omp parallel for simd reduction(inscan, + : s)
  for (int i = 0; i < 30; i++) {
    std::string w = std::to_string(s);
    e[i] = s + (w.empty() ? 1000 : 0);
#pragma omp scan exclusive(s)
    std::vector<int> z(i, 1);
    for (int q : z) s += q;
  }
  std::printf("%d %d %d\n", e[0], e[29], s);
}
