// The member is indexed: the access leaves the region the summary names, so the method has no summary.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Span { int *p; long n; int at(long i) const { return p[i]; } };
int main() {
  int a[4] = {1, 2, 3, 4};
  Span s{a, 4};
  return s.at(2);
}
