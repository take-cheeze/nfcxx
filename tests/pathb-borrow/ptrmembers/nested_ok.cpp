// A pointer member of a struct member, and a struct with a reference member beside a pointer member.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 0
struct In { const int *q; };
struct Out {
  long k;
  In in;
  int *w;
  int rd() const { return *in.q + *w; }
};
struct R {
  int &r;
  int *p;
  int both() const { return r + *p; }
};
int main() {
  int a = 1, b = 2;
  Out o{0, {&a}, &b};
  R x{a, &b};
  return o.rd() + x.both();
}
