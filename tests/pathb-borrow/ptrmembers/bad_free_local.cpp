// The same with a pointee that is a local: the callee cannot free it, the call is refused.
// EXIT: 3
// DIAG: refused:
// ALL: 3
#include <cstdlib>
struct Box {
  int *p;
  long n;
  void zap() { free(p); }
};
int main() {
  int x = 1;
  Box b{&x, 1};
  b.zap();
  return 0;
}
