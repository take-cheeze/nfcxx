// The base's bytes are still required: a caller whose base member is unset is reported, whatever it set of the derived class.
// EXIT: 1
// DIAG: main: uninitialized: q
// ALL: 1
struct P { int a; };
struct Q : P {
  int y;
};
int kp(P p) { return p.a; }
int through(Q &q) { return kp(q); }
int main() {
  Q q;
  q.y = 2;
  return through(q);
}
