// EXIT: 3
// DIAG: refused: contracted calls require direct function symbols
// A function pointer member can hold any function (or an address cast to one): no summary names the callee.
struct Handler {
  void (*fn)(int *);
  void *ctx;
};
static void bump(int *p) { ++*p; }
int run(Handler *h) {
  int x = 1;
  h->fn(&x);
  return x;
}
[[nfcxx::unchecked]] int main() {
  Handler h{bump, nullptr};
  return run(&h) == 2 ? 0 : 1;
}
