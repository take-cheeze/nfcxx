// default and defaultmap with a category on objects of classes, in templates, and in a combined directive.
#include <cstdio>
#include <string>
#include <vector>
struct C { std::string s; C(const char *p) : s(p) {} C(const C &o) : s(o.s + "'") {} };
template<class T> static void f(T v, int n)
{
  T w = v, &r = w;
  int k = 1;
#pragma omp target defaultmap(firstprivate : aggregate) defaultmap(tofrom : scalar)
  { w = T(); k++; }
  bool same = w == v;
#pragma omp target defaultmap(firstprivate)
  { r = T(); n = 0; }
  std::printf("%d %d %d %d\n", same, k, n, w == v);
}
int main()
{
  C c("a");
  std::vector<int> v(3, 1);
  int x = 0;
#pragma omp parallel default(firstprivate : aggregate) num_threads(2) reduction(+ : x)
  { c.s += "b"; v[0]++; x += c.s == "a'b" && v[0] == 2; }
  std::printf("%s %d %d\n", c.s.c_str(), v[0], x);
#pragma omp parallel default(firstprivate : scalar) num_threads(1)
  { c.s += "b"; v[0]++; x = 9; }
  std::printf("%s %d %d\n", c.s.c_str(), v[0], x);
#pragma omp target teams defaultmap(firstprivate : aggregate) num_teams(1)
  { c.s += "c"; v[0]++; }
#pragma omp target parallel defaultmap(firstprivate : aggregate) defaultmap(tofrom : scalar) num_threads(3)
  {
#pragma omp atomic
    v[0]++;
#pragma omp barrier
#pragma omp single
    { x = v[0]; c.s = ""; }
  }
  std::printf("%s %d %d\n", c.s.c_str(), v[0], x);
#pragma omp target default(private : aggregate)
  { int y[2] = { 1, 2 }; x = y[1]; }
  f<std::string>("abc", 4);
  f(std::vector<int>(2, 5), 4);
  f(2.5, 4);
}
