#include <cstdio>
#include <memory>
#include <string>
#include <vector>
struct P { int v; P(int x = 0) : v(x) {} P(const P &o) : v(o.v + 100) {} ~P() { v = -1; } };
long total;
void add(long n) {
#pragma omp atomic
  total += n; }
void orphan(P p, const P &r, std::string s) { P q(1);
#pragma omp parallel num_threads(2)
  { }
#pragma omp task
  { add(p.v + r.v + q.v + s.size()); s += "x"; }
  q.v = 50; s.clear();
#pragma omp task shared(q)
  add(q.v);
#pragma omp taskwait
}
template <class T> void tmpl(T x) {
#pragma omp parallel num_threads(3)
#pragma omp single
  for (int i = 0; i < 3; i++) { T y = x; std::vector<T> z(4, x);
#pragma omp task
    { T w = y; add(z.size() + sizeof w);
#pragma omp task
      { z.push_back(y); add(z.size()); }
      z.push_back(y); add(z.size()); }
    if (i & 1)
#pragma omp task
      for (T &e : z) if (&e) add(1); else add(2);
  } }
int main() {
  std::vector<std::unique_ptr<int>> u; u.emplace_back(new int(4)); P o(3); std::string arr[2] = { "ab", "cde" };
#pragma omp parallel num_threads(3) firstprivate(o)
  {
#pragma omp single
    { std::string s = "a string that is allocated on the heap"; int n = 2;
#pragma omp task
      { add(*u[0] + s.size() + o.v + n); s += "x"; }
      s = "another one that is allocated on the heap as well"; o.v = 9;
#pragma omp task
      add(s.size() + o.v);
#pragma omp task
      if (o.v) { P s(7); add(s.v); } else add(0);
#pragma omp taskloop grainsize(1)
      for (int i = 0; i < 4; i++) { s += "z"; add(s.size() > 60 ? 1000 : s.size() > 49); }
#pragma omp task default(shared)
      add(s.size());
#pragma omp taskwait
    } }
  printf("%ld\n", total);
#pragma omp parallel num_threads(2)
#pragma omp single
#pragma omp task
  add(arr[0].size() + arr[1].size() + u.size());
  printf("%ld\n", total);
  orphan(P(5), P(6), "by value and long enough for the heap"); printf("%ld\n", total);
  tmpl(1); tmpl(std::string("text")); printf("%ld\n", total);
}
