// A constructor that binds a reference member to its argument gets (into 0 0 (from-arg 1 0 KIND)): the caller lends
// the argument for as long as the object holds it, shared for a const reference, exclusive otherwise.
// EXIT: 0
// DIAG: (returns void (into 0 0 (from-arg 1 0 shared)))
// ALL: 0
struct Buf { int n; int sum; };
struct Reader {
  const Buf &b;
  Reader(const Buf &x) : b(x) {}
  int next() const { return b.n + b.sum; }
};
struct Writer {
  Buf &b;
  Writer(Buf &x) : b(x) {}
  void add(int v) { b.sum += v; b.n++; }
};
int main() {
  Buf buf{0, 0};
  Writer w(buf);
  w.add(3);
  w.add(4);
  Reader r(buf);
  return r.next() == 9 ? 0 : 1;
}
