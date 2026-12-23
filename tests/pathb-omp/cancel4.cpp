// cancel without exceptions (-fno-exceptions): the destructor calls at the ends of the blocks that the jump leaves.
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>
std::atomic<int> live, made;
struct S { int v; S(int n = 0) : v(n) { ++live; ++made; } S(const S &o) : v(o.v) { ++live; ++made; } ~S() { --live; } };
static int go(int n) { return n; }
template <class T> int tmpl(T n) { std::atomic<int> k(0);
#pragma omp parallel for num_threads(4)
  for (int i = 0; i < 100; i++) { T t(n); std::string s(100, 'x');
#pragma omp cancel for
    k += int(s.size()) + t.v; }
  return k; }
int main() {
  std::atomic<int> hit(0);
#pragma omp parallel num_threads(4)
  { S top(1);
#pragma omp for schedule(dynamic)
    for (int i = 0; i < 1000; i++) {
      S a(i); S arr[3];
      if (i >= 10) { S b(a); const S &r = S(5);
        { S c(2);
#pragma omp cancel for
          hit += c.v + r.v; } }
      hit += go(S(1).v);
#pragma omp cancellation point for
      S late(7); hit += go(late.v); const S &after = S(9); hit += after.v;
    }
#pragma omp atomic update
    top.v++;
  }
  printf("%d %d\n", live.load(), hit > 0);
#pragma omp parallel num_threads(4)
  { S p(1); std::vector<S> v(5); S q;
#pragma omp for private(q) schedule(static)
    for (int i = 0; i < 40; i++) { S in(3); q.v = in.v; }
    for (int i = 0; i < 40; i++) { S in(3); q.v = in.v;
      if (i % 10 == 1) {
#pragma omp cancel parallel
      }
    }
#pragma omp barrier
    printf("no\n"); }
  printf("%d\n", live.load());
#pragma omp parallel num_threads(4)
#pragma omp single
#pragma omp taskgroup
  for (int i = 0; i < 20; i++)
#pragma omp task
  { S t(i), u[2];
#pragma omp cancel taskgroup
    printf("no\n"); }
  printf("%d\n", live.load());
#pragma omp parallel sections
  {
#pragma omp section
    { S t;
#pragma omp cancel sections
      printf("no\n"); }
  }
  printf("%d\n", live.load()); printf("%d\n", tmpl(S(3)));
  printf("%d\n", live.load()); }
