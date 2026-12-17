// EXIT: 0
// The sized atomic builtins std::atomic and libstdc++'s reference counts use, on a global counter and on a heap object: fetch_add,
// fetch_sub, load, store and the <ext/atomicity.h> helpers take the counter as external memory (or memory a place owns, exclusively).
#include <atomic>
#include <ext/atomicity.h>
static std::atomic<int> g{0};
static std::atomic<unsigned long> big{0};
static _Atomic_word counter = 0;
static int f() {
  int a = g.fetch_add(2, std::memory_order_relaxed);
  int b = g.fetch_sub(1);
  int c = g.load();
  g.store(5);
  unsigned long d = big.load(std::memory_order_acquire) + big.fetch_add(1);
  std::atomic<int> *h = new std::atomic<int>(1);
  h->fetch_add(1);
  int e = h->load();
  delete h;
  __gnu_cxx::__atomic_add_dispatch(&counter, 1);
  int old = __gnu_cxx::__exchange_and_add_dispatch(&counter, -1);
  return a + b + c + e + old + (int)d;
}
int main() { return f() > 1000 ? 1 : 0; }
