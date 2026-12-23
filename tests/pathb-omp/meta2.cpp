// metadirective chosen while the program runs, in C++: a loop over iterators, directives inside the statement, a template.
#include <cstdio>
#include <string>
#include <vector>
#include <omp.h>
template <class T> T total(const std::vector<T> &v, bool par) {
  T s = T();
  int inside = 0;
#pragma omp metadirective when(user = {condition(par && v.size() > 4)}: parallel for num_threads(4) reduction(+ : s) reduction(+ : inside)) \
    when(user = {condition(v.size() > 100)}: simd reduction(+ : s)) default(nothing)
  for (auto it = v.begin(); it != v.end(); ++it) {
    std::string note = std::to_string(*it);
#pragma omp critical
    { if (note.empty()) s += 1000; }
    if (omp_in_parallel()) inside++;
    s += *it;
  }
  return s * 2 + (inside > 0);
}
struct Box {
  std::vector<int> v;
  int sum(int mode) {
    int s = 0;
#pragma omp metadirective when(user = {condition(mode == 1)}: parallel num_threads(2) reduction(+ : s)) \
    when(user = {condition(mode == 2)}: single) otherwise(critical)
    {
      for (int x : v) s += x;
      s += omp_in_parallel() ? 1000 : 0;
    }
    return s;
  }
};
int main() {
  std::vector<long> a;
  for (long i = 0; i < 50; i++) a.push_back(i);
  std::vector<int> b{1, 2, 3};
  Box box{b};
  std::printf("%ld %ld %d %d\n", total(a, true), total(a, false), total(b, true), total(b, false));
  std::printf("%d %d %d\n", box.sum(1), box.sum(2), box.sum(3));
  int n = 0;
#pragma omp parallel num_threads(3)
  {
#pragma omp metadirective when(construct = {parallel}, user = {condition(omp_get_thread_num() >= 0)}: atomic) default(critical)
    n += 1;
  }
  std::printf("%d\n", n);
}
