// EXPECT: 0
// Exceptions in several threads at once through code qbemir compiled (tests/qbe-mir/cases.sh): each thread throws
// and catches in a loop while the others do, through frames with destructors. qbemir's code tests after each call
// whether an exception landed there: in a small function a count of every thread's landed exceptions, in a function
// with many such calls this thread's own flag (QBEMIR_EHSHARED picks the bound; both must keep each thread's
// exception to that thread). big() has enough calls in its try for the second, step() few enough for the first.
#include <pthread.h>
#include <stdexcept>

struct Count {
  long *n;
  ~Count() { ++*n; }
};

__attribute__((noinline)) long work(long i, long k) {
  if (i % k == 0) throw std::runtime_error("thrown");
  return i & 3;
}

__attribute__((noinline)) long step(long i, long k, long *dtors) {
  Count c{dtors};
  return work(i, k) + work(i + 1, k);
}

__attribute__((noinline)) long big(long i, long k, long *dtors) {
  Count c{dtors};
  long s = 0;
  s += work(i, k); s += work(i + 1, k); s += work(i + 2, k); s += work(i + 3, k);
  s += work(i + 4, k); s += work(i + 5, k); s += work(i + 6, k); s += work(i + 7, k);
  s += work(i + 8, k); s += work(i + 9, k); s += work(i + 10, k); s += work(i + 11, k);
  s += work(i + 12, k); s += work(i + 13, k); s += work(i + 14, k); s += work(i + 15, k);
  s += work(i + 16, k); s += work(i + 17, k); s += work(i + 18, k); s += work(i + 19, k);
  return s;
}

struct Arg {
  long k, caught, dtors, sum;
};

static void *run(void *p) {
  Arg *a = static_cast<Arg *>(p);
  for (long i = 1; i <= 20000; i++) {
    try {
      a->sum += step(i, a->k, &a->dtors);
    } catch (std::runtime_error &) {
      a->caught++;
    }
    try {
      a->sum += big(i * 100, a->k, &a->dtors);
    } catch (std::runtime_error &) {
      a->caught++;
    }
  }
  return nullptr;
}

int main() {
  enum { N = 4 };
  pthread_t t[N];
  Arg a[N];
  for (int n = 0; n < N; n++) {
    a[n] = Arg{3 + 2 * n, 0, 0, 0};
    if (pthread_create(&t[n], nullptr, run, &a[n]) != 0) return 1;
  }
  for (int n = 0; n < N; n++) pthread_join(t[n], nullptr);
  for (int n = 0; n < N; n++) {
    long k = a[n].k, caught = 0, sum = 0;
    for (long i = 1; i <= 20000; i++) {   // what the thread must have seen
      if (i % k == 0 || (i + 1) % k == 0) caught++;
      else sum += (i & 3) + ((i + 1) & 3);
      long j = i * 100, thrown = 0, s = 0;
      for (long m = 0; m < 20; m++)
        if ((j + m) % k == 0) { thrown = 1; break; } else s += (j + m) & 3;
      if (thrown) caught++;
      else sum += s;
    }
    if (a[n].caught != caught) return 2 + n;
    if (a[n].sum != sum) return 10 + n;
    if (a[n].dtors != 2 * 20000) return 20 + n;
  }
  return 0;
}
