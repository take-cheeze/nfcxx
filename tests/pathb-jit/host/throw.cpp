// Compiled by nfcxx (Path B) to IL and called by host.cpp there's program: an exception that this code throws and the host catches.
#include <stdexcept>
struct G { int *p; ~G() { *p += 10; } };
__attribute__((noinline)) static long deep(long a, long b, int n) {
  if (n == 0) throw std::out_of_range("deep");
  long c = a * 7 + b;
  long r = deep(b, c, n - 1);
  return r + c + a;
}
extern "C" long jit_entry(int n, int *g) {
  G guard{g};
  return deep(1, 2, n);
}
// a local function with a class result: on AArch64 its body is the local NAME.nfcxxhid, which an entry in assembly jumps to
struct R {
  long v;
  long *live;
  R(long n, long *l) : v(n), live(l) { ++*l; }
  R(const R &o) : v(o.v), live(o.live) { ++*live; }
  ~R() { --*live; }
};
__attribute__((noinline)) static R named(int n, long *live) {
  R r(n, live);
  if (n > 100) throw n;
  r.v += 1000;
  return r;
}
extern "C" long jit_named(int n) {
  long live = 0, v = 0;
  { v = named(n, &live).v; }
  return live == 0 ? v : -1;
}
extern "C" long jit_catch(int n) {
  long r = 0;
  for (int i = 0; i < n; i++) {
    try {
      throw i;
    } catch (const std::exception &) {
      return -1;
    } catch (...) {
      r += 3;
    }
  }
  return r;
}
int main() { return 0; }
