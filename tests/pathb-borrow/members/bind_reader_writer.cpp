// A reader and a writer of the same object cannot both be in use: the writer's loan is exclusive.
// EXIT: 1
// DIAG: loan-conflict: buf
// ALL: 1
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
  Reader r(buf);
  Writer w(buf);
  w.add(3);
  return r.next() == 3 ? 0 : 1;
}
