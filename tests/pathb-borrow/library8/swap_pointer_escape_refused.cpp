// EXIT: 3
// DIAG: refused:
// The swap would move the address of a local into a heap object that outlives it: the `into` effect stores it into external memory, which the escape rule refuses.
#include <utility>
struct H {
  void *p;
};
static int f() {
  H *h = new H{};
  {
    int x = 1;
    void *q = &x;
    std::swap(h->p, q);
  }
  int r = *static_cast<int *>(h->p);
  delete h;
  return r & 0;
}
int main() { return f(); }
