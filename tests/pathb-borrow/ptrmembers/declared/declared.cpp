// Source of declared.ir: the contracts of inference, a plain pointer member held beside a declared one (lowered with
// NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir, the inferred call-effects lines prepended).
struct Box {
  int *p;
  long n;
  int get() const { return *p; }
  void set(int v) { *p = v; }
};
int main() {
  int x = 1;
  Box b{&x, 1};
  b.set(2);
  return b.get();
}
