// The second test of paths_again_ok.cpp where something may have changed what it reads: every function may use a local whose
// block ended.
#include <cstring>
#include <vector>
static bool big(int n) { return n > 3; }
static bool even(const int *p) { return *p % 2 == 0; }
static int calls;
static bool odd_call() { return ++calls % 2 != 0; }
static int limit;
static bool over(int n) { return n > limit; }
static bool low(volatile int *p) { return *p < 3; }
static void bump(int *q) { ++*q; }

#define SHAPE(name, args, decl, test, between, again)                           \
  int name args {                                                               \
    decl;                                                                       \
    int z = 1;                                                                  \
    int *p = &z;                                                                \
    int r = 0;                                                                  \
    {                                                                           \
      int k = 5;                                                                \
      if (test) p = &k;                                                         \
    }                                                                           \
    between;                                                                    \
    if (again) r = *p;                                                          \
    return r;                                                                   \
  }

SHAPE(argument_written, (int n), , big(n), n++, !big(n))
SHAPE(callee_writes, (), , odd_call(), , !odd_call())
SHAPE(pointee_written, (int *q), , even(q), ++*q, !even(q))
SHAPE(global_written, (int n), , over(n), limit = 1, !over(n))
SHAPE(volatile_read, (volatile int *q), , low(q), , !low(q))
SHAPE(element_written, (int i, bool *have), , have[i & 3], have[0] = false, !have[i & 3])
SHAPE(element_copied, (int i, bool *have, const bool *from), , have[i & 3], std::memcpy(have, from, 4), !have[i & 3])
SHAPE(written_by_callee, (int *q), , *q == 0, bump(q), *q != 0)
SHAPE(written_by_name, (), int flag = calls; int *fp = &flag, *fp == 0, flag = 1, *fp != 0)
SHAPE(bits_flipped, (std::vector<bool> &have, int i), , have[i], have.flip(), !have[i])
SHAPE(size_changed, (std::vector<int> &v), , v.empty(), v.push_back(1), !v.empty())

int main() { return 0; }
