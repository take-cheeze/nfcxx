// restrict(...) with nfcxx's front end (-fcppamp, which --amp passes): overloads on disjoint restrictions, chosen by the
// caller's restriction, and lambdas that take the restriction around them. Other compilers drop restrict(...), so this one
// is built with nfcxx only.
#include <amp.h>
#include <cstdio>
#include <vector>
using namespace concurrency;

int where() restrict(amp) { return 1; }
int where() restrict(cpu) { return 2; }
int both() restrict(cpu, amp) { return 3; }

struct S {
  int get() const restrict(amp) { return 10; }
  int get() const restrict(cpu) { return 20; }
};

template <class T> T add_both(T x) restrict(cpu, amp) { return x + both(); }

int inner(int i) restrict(amp) {
  auto twice = [](int x) { return x * where(); };  // inherits amp
  auto one = [] { return where(); };
  return twice(i) + one();
}

int main() {
  std::vector<int> out(8, -1);
  array_view<int, 1> v(8, out);
  parallel_for_each(v.extent, [=](index<1> i) restrict(amp) {
    S s;
    v[i] = where() * 1000 + s.get() * 10 + add_both(i[0]) + inner(i[0]) * 10000;
  });
  v.synchronize();
  int bad = 0;
  for (int i = 0; i < 8; i++) {
    int want = 1000 + 100 + i + 3 + (i + 1) * 10000;
    if (out[i] != want) {
      std::printf("item %d: %d, want %d\n", i, out[i], want);
      bad++;
    }
  }
  S s;
  if (where() != 2 || s.get() != 20 || add_both(1) != 4) {
    std::printf("host overloads: %d %d %d, want 2 20 4\n", where(), s.get(), add_both(1));
    bad++;
  }
  std::printf(bad ? "restrict FAIL %d\n" : "restrict ok\n", bad);
  return bad != 0;
}
