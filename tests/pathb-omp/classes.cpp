#include <atomic>
#include <cstdio>
#include <omp.h>
#include <string>
#include <vector>
static std::atomic<int> live(0), made(0);
struct Big {
  std::vector<int> v;
  int tag;
  Big() : tag(1) { live++; made++; }
  Big(const Big &o) : v(o.v), tag(o.tag) { live++; made++; }
  Big &operator=(const Big &o) { v = o.v; tag = o.tag; return *this; }
  ~Big() { live--; }
};
struct Vec { double x, y; Vec(double a = 0, double b = 0) : x(a), y(b) {} Vec &operator+=(const Vec &o) { x += o.x; y += o.y; return *this; } };
#pragma omp declare reduction(+ : Vec : omp_out += omp_in)
#pragma omp declare reduction(far : int, long : omp_out = omp_in > omp_out ? omp_in : omp_out) initializer(omp_priv = -1000)
#pragma omp declare reduction(app : std::vector<int> : omp_out.insert(omp_out.end(), omp_in.begin(), omp_in.end()))
namespace N {
struct M { int m[2][2]; };
static void mul(M &a, const M &b) { M r = { { { 0, 0 }, { 0, 0 } } }; for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) for (int k = 0; k < 2; k++) r.m[i][j] += a.m[i][k] * b.m[k][j]; a = r; }
static void ident(M *m) { m->m[0][0] = m->m[1][1] = 1; m->m[0][1] = m->m[1][0] = 0; }
#pragma omp declare reduction(* : M : mul(omp_out, omp_in)) initializer(ident(&omp_priv))
#pragma omp declare reduction(mmul : M : mul(omp_out, omp_in)) initializer(ident(&omp_priv))
static int diag(int n) {
  M p; ident(&p);
  M step = { { { 1, 1 }, { 0, 1 } } };
#pragma omp parallel for reduction(* : p)
  for (int i = 0; i < n; i++) mul(p, step);
  return p.m[0][1];
}
}
template <class T, int Threads> static long tmpl(T init, int n) {
  T total = init;
  int seen = 0;
#pragma omp parallel num_threads(Threads) reduction(+ : total, seen)
  {
    seen++;
#pragma omp for schedule(dynamic, Threads + 1)
    for (int i = 0; i < n; i++) total += T(i);
  }
  return seen * 1000000L + (long)total;
}
struct Acc {
  int sum;
  std::string name;
  int run(int n) {
#pragma omp parallel for reduction(+ : sum)
    for (int i = 0; i < n; i++) sum += i;
    return sum;
  }
};
template <int C> static int nest() {
  int c = 0;
#pragma omp parallel for collapse(2) reduction(+ : c)
  for (int i = 0; i < 5; i++) for (int j = 0; j < 6; j++) c += i * j;
  return c;
}
int main() {
  {
    Big a; a.v.assign(5, 7); a.tag = 9;
    std::string s = "a string that is too long for the small buffer", last;
    int bad = 0;
#pragma omp parallel num_threads(4) firstprivate(a, s) reduction(+ : bad)
    {
      if (a.v.size() != 5 || a.tag != 9 || s.size() != 46) bad++;
      a.v.push_back(omp_get_thread_num()); s += "x";
      if (a.v.size() != 6 || s.size() != 47) bad++;
    }
    printf("first %d %zu %zu live %d\n", bad, a.v.size(), s.size(), live.load());
#pragma omp parallel num_threads(3) private(a) reduction(+ : bad)
    { bad += a.tag != 1 || !a.v.empty(); a.tag = 5; }
#pragma omp parallel for lastprivate(last) firstprivate(s) private(a)
    for (int i = 0; i < 40; i++) { last = s + std::to_string(i); a.tag += i; }
    printf("last %s bad %d live %d\n", last.c_str(), bad, live.load());
    Big arr[2][3]; arr[1][2].tag = 6;
#pragma omp parallel num_threads(2) firstprivate(arr) reduction(+ : bad)
    bad += arr[1][2].tag != 6 || arr[0][0].tag != 1;
    printf("arr %d live %d\n", bad, live.load());
    std::string got;
#pragma omp parallel num_threads(4) private(got) reduction(+ : bad)
    {
#pragma omp single copyprivate(got)
      got = "copied to all of the threads in the team";
      bad += got.size() != 40;
    }
    printf("copyprivate %d\n", bad);
  }
  printf("live %d\n", live.load());
  {
    long tot = 0;
#pragma omp parallel num_threads(4)
#pragma omp single
    {
      for (int i = 0; i < 20; i++) {
        std::string t = "task number with a long name " + std::to_string(i);
        Big b; b.v.assign(i, 1);
#pragma omp task firstprivate(t, b, i) shared(tot)
        {
          long add = (long)t.size() + (long)b.v.size() + i;
          b.v.clear(); t.clear();
#pragma omp atomic
          tot += add;
        }
      }
      Big c; c.tag = 3;
#pragma omp taskloop firstprivate(c) num_tasks(5) shared(tot)
      for (int i = 0; i < 10; i++)
#pragma omp atomic
        tot += c.tag;
    }
    printf("tasks %ld live %d\n", tot, live.load());
  }
  {
    Vec v(100, 0), va[2]; std::vector<int> all; int f = -5; long g = 3;
#pragma omp parallel for reduction(+ : v, va) reduction(app : all) reduction(far : f, g)
    for (int i = 0; i < 50; i++) { v += Vec(i, 1); va[i % 2] += Vec(1, i); all.push_back(i); if (i == 33) { f = 44; g = 2; } }
    long s = 0; for (int x : all) s += x;
    printf("udr %g %g %g %g %zu %ld %d %ld\n", v.x, v.y, va[0].y, va[1].x, all.size(), s, f, g);
    N::M p; N::ident(&p); N::M one = { { { 1, 2 }, { 0, 1 } } };
#pragma omp parallel for reduction(N::mmul : p)
    for (int i = 0; i < 9; i++) N::mul(p, one);
    printf("mat %d %d\n", N::diag(30), p.m[0][1]);
  }
  printf("tmpl %ld %ld nest %d %d\n", tmpl<int, 3>(5, 100), tmpl<double, 2>(0.5, 10), nest<1>(), nest<2>());
  Acc acc = { 10, "x" }; 
  printf("member %d\n", acc.run(100));
  {
    int r = 1, k = 3; double w[4] = { 0, 0, 0, 0 };
    auto lam = [&](int n) {
#pragma omp parallel for num_threads(k) schedule(static, k) reduction(+ : r, w)
      for (int i = 0; i < n; i++) { r += i; w[i % 4] += 1; }
#pragma omp parallel num_threads(k) firstprivate(k)
      { k += 5; }
      return r + k;
    };
    int lr = lam(10); printf("lambda %d %g\n", lr, w[1]);
    auto byval = [r, k]() mutable {
#pragma omp parallel for reduction(max : r) if (k > 2)
      for (int i = 0; i < 500; i++) if (i > r) r = i;
      return r;
    };
    printf("byval %d %d\n", byval(), r);
    struct P { int a; long b; } pr = { 2, 3 };
    auto &[pa, pb] = pr;
    int cnt = 0;
    int dv[4];
#pragma omp parallel num_threads(pa + 1) reduction(+ : cnt)
    cnt++;
#pragma omp parallel
#pragma omp single
    {
#pragma omp task depend(out : dv[0 : 2], pr.a) shared(dv)
      dv[0] = 5;
#pragma omp task depend(in : dv[0]) shared(dv)
      dv[1] = dv[0] + 1;
    }
    printf("sb %d %ld dep %d\n", cnt, (long)pb, dv[1]);
  }
  printf("end live %d\n", live.load());
}
