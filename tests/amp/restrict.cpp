// restrict(...) with nfcxx's front end (-fcppamp, which --amp passes): overloads on disjoint restrictions, chosen by the
// caller's restriction (or, for a cpu, amp caller, by the pass), and lambdas that take the restriction around them. Other compilers drop restrict(...), so this one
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

// A restrict(cpu, amp) function calls a pair split into restrict(cpu) and restrict(amp) ones: its copy in the device pass
// takes the amp one, the host's copy the cpu one. With --cpu (AMP_CPU) the kernels run the host's copy.
int pick(int) restrict(cpu) { return 1; }
int pick(int) restrict(amp) { return 2; }
template <class T> T picked(T x) restrict(amp) { return x + 20; }
template <class T> T picked(T x) restrict(cpu) { return x + 10; }
struct Split {
  int get() const restrict(cpu) { return 100; }
  int get() const restrict(amp) { return 200; }
};
int shared(int i) restrict(cpu, amp) {
  Split s;
  return pick(i) * 1000 + picked(i) + s.get() * 10000;
}
#ifdef AMP_CPU
const int kernel_copy = 1001010;
#else
const int kernel_copy = 2002020;
#endif

// What restrict(amp) code may contain; the body rules (restrict_body.cpp) must not refuse it. Only compiled.
const int limit = 3;
constexpr float table[2] = {1, 2};
struct Params { float x, y; bool b; int n; };
enum Kind { kFirst, kSecond };
template <class T> T square(T x) restrict(cpu, amp) { return x * x; }
int allowed(int n, unsigned u, long l, unsigned long ul, float a, double d, bool b) restrict(amp) {
  Params p{a, a, b, n};
  int arr[4][2] = {};
  int* q = &arr[n & 3][0];
  int& r = arr[0][1];
  static const int fixed[2] = {1, 2};
  tile_static int scratch[4];
  Kind k = kSecond;
  auto add = [&](int i) { return i + r; };
  for (int i = 0; i < limit; i++) {
    if (i == 1) continue;
    if (i == 2) break;
    switch (i) {
      case 0: scratch[i] = i; break;
      default: break;
    }
  }
  return p.n + square(*q) + fixed[b] + static_cast<int>(table[0] + d) + add(static_cast<int>(sizeof(char))) + k +
         static_cast<int>(u + l + ul) + (p.b && b) + scratch[0];
}

int main() {
  std::vector<int> split(8, -1);
  array_view<int, 1> sv(8, split);
  parallel_for_each(sv.extent, [=](index<1> i) restrict(amp) { sv[i] = shared(i[0]); });
  sv.synchronize();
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
  for (int i = 0; i < 8; i++) {
    if (split[i] != kernel_copy + i) {
      std::printf("split item %d: %d, want %d\n", i, split[i], kernel_copy + i);
      bad++;
    }
  }
  if (shared(0) != 1001010) {
    std::printf("split on the host: %d\n", shared(0));
    bad++;
  }
  S s;
  if (where() != 2 || s.get() != 20 || add_both(1) != 4) {
    std::printf("host overloads: %d %d %d, want 2 20 4\n", where(), s.get(), add_both(1));
    bad++;
  }
  std::printf(bad ? "restrict FAIL %d\n" : "restrict ok\n", bad);
  return bad != 0;
}
