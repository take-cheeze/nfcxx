#include <atomic>
#include <cstdio>
// std::atomic and the __atomic_ and __sync_ built-ins. RV32 gcc has no libatomic to compare with: atomic.out is what x86-64's g++
// builds print. qemu runs in user mode, which may not mask interrupts, so the runtime's lock is replaced.
#ifdef __riscv
extern "C" unsigned __nfcxx_atomic_lock() { return 0; }extern "C" void __nfcxx_atomic_unlock(unsigned) {}
#endif
struct P { int a, b, c; };
std::atomic<int> a; std::atomic<long long> b; std::atomic<bool> f; std::atomic<short> s; std::atomic<char> c; std::atomic<unsigned long long> u; std::atomic<P> p; std::atomic_flag fl = ATOMIC_FLAG_INIT; std::atomic<int *> ip; std::atomic<float> fa;
int arr[4]; volatile int vi; long vl;
int main() {
  a += 3; a.store(a.load() + 1); b += 5; int e = 4; bool k = a.compare_exchange_strong(e, 9); f.exchange(true);
  printf("%d %d %d %d %d\n", a.load(), (int)b.load(), (int)f.load(), k, e);
  e = 1; k = a.compare_exchange_weak(e, 2, std::memory_order_acq_rel, std::memory_order_relaxed); printf("%d %d\n", k, e);
  s = 7; s -= 9; c ^= 'x'; u = 1ull << 40; u |= 3; u &= ~1ull; a++; --b; printf("%d %d %llu %d %lld\n", s.load(), c.load(), u.load(), a.fetch_sub(2), b.load());
  p.store({1,2,3}); P q = p.load(), r = p.exchange({4,5,6}); P x = {0,0,0}; bool k2 = p.compare_exchange_strong(x, q); printf("%d %d %d %d %d\n", q.c, r.a, x.b, k2, p.is_lock_free());
  bool t1 = fl.test_and_set(), t2 = fl.test_and_set(); fl.clear(); printf("%d %d %d\n", t1, t2, fl.test_and_set());
  ip = arr; ip += 2; fa.store(1.5f); fa = fa.load() * 4; std::atomic_thread_fence(std::memory_order_seq_cst);
  __sync_fetch_and_add(&vl, 5); __sync_synchronize(); int old = __sync_val_compare_and_swap(&vi, 0, 3); bool bb = __sync_bool_compare_and_swap(&vi, 3, 4);
  int t = __sync_add_and_fetch(&vi, 10); __sync_fetch_and_or(&vl, 8); __sync_lock_release(&vl); 
  printf("%d %d %d %d %d %d %ld\n", (int)(ip.load() - arr), (int)fa.load(), old, bb, t, vi, vl);
}
