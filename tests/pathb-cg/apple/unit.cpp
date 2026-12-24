// What the driver and the code generator write in Mach-O's own terms: weak definitions, a constructor, thread-local variables, exception
// tables, helpers, a jump table, an alias of a constructor, atomic operations. main returns the number of the first check that fails.
#include <stdarg.h>
template <class T> struct Atomic {
  T v;
  T add(T x) { return __atomic_fetch_add(&v, x, __ATOMIC_SEQ_CST); }
  bool cas(T e, T d) { return __atomic_compare_exchange_n(&v, &e, d, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }
};
int ext = 6;
thread_local int here = 4;
static thread_local long zero;
struct V {
  int k;
  V(int x) : k(x) {}
  virtual ~V() {}
  virtual int f() { return k; }
};
struct W : V {
  W(int x);
  int f() override { return V::f() * 2; }
};
W::W(int x) : V(x) {}
inline int once() { static int n = ext++; return n; }
static Atomic<long> al;
static Atomic<int> ai;
extern "C" __attribute__((constructor)) void ctor() { al.v = 5; }
__attribute__((noinline)) int sum(int n, ...) {
  va_list v;
  va_start(v, n);
  int s = 0;
  va_arg(v, long);
  while (n--) s += va_arg(v, int) + (int)va_arg(v, double);
  va_end(v);
  return s;
}
__attribute__((noinline)) int sw(int x) {
  switch (x) {
    case 0: return 5;
    case 1: return 7;
    case 2: return 8;
    case 3: return 1;
    case 4: return 9;
    case 5: return 77;
    case 6: return 13;
  }
  return 0;
}
__attribute__((noinline)) int tr(int x) {
  try {
    if (x > 3) throw x;
    if (x > 2) throw 2.5;
    return 1;
  } catch (int y) { return y + 1; }
}
int main() {
  V *v = new W(21);
  if (v->f() != 42) return 1;
  delete v;
  if (once() != 6 || once() != 6 || ext != 7) return 2;
  if (al.add(3) != 5 || al.v != 8 || !al.cas(8, 1l << 40) || al.cas(8, 1) || al.v != 1l << 40) return 3;
  if (ai.add(-1) != 0 || !ai.cas(-1, 7) || ai.cas(-1, 3) || ai.v != 7) return 4;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  __atomic_store_n(&al.v, -9l, __ATOMIC_RELEASE), __atomic_store_n(&ai.v, 6, __ATOMIC_SEQ_CST);
  if (__atomic_load_n(&al.v, __ATOMIC_ACQUIRE) != -9 || __atomic_load_n(&ai.v, __ATOMIC_SEQ_CST) != 6) return 10;
  if (sum(2, 1l, 3, 4.0, 5, 6.0) != 18) return 5;
  if (sw(0) + sw(3) + sw(6) != 19 || sw(7) || sw(-1)) return 6;
  if (tr(1) != 1 || tr(8) != 9) return 7;
  int d = 0;
  try { tr(3); } catch (double x) { d = (int)(x * 2); }
  if (d != 5) return 8;
  zero += here++;
  return here != 5 || zero != 4 ? 9 : 0;
}
