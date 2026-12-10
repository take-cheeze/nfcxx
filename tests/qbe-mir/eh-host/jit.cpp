// The JIT side of tests/qbe-mir/eh-host.sh: compiled by nfcxx (Path B) to IL, run by qbemir inside host.cpp.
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
int main() { return 0; }
