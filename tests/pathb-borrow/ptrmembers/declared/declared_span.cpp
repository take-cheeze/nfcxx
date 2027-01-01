// Source of declared_span.ir: an indexed pointer member, (held 0 0 span), declared by hand (lowered with
// NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir, the inferred call-effects line put after the module's first).
struct Span {
  int *p;
  long n;
  int at(long i) const { return p[i]; }
};
int main() {
  int a[4] = {1, 2, 3, 4};
  Span s{a, 4};
  return s.at(2);
}
