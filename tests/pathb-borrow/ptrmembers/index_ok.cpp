// The member is indexed and read: the method reads the rest of the object the member points into, (held 0 0 span), and the
// caller checks that whole rest (here the array, every element of it initialized).
// EXIT: 0
// DIAG: ok:
// ALL: 0
struct Span { int *p; long n; int at(long i) const { return p[i]; } };
int main() {
  int a[4] = {1, 2, 3, 4};
  Span s{a, 4};
  return s.at(2) == 3 ? 0 : 1;
}
