// A writer holds its object exclusively while it is used: a direct write to the object in between conflicts.
// EXIT: 1
// DIAG: loan-conflict: buf
// ALL: 1
struct Buf { int n; int sum; };
struct Writer {
  Buf &b;
  Writer(Buf &x) : b(x) {}
  void add(int v) { b.sum += v; b.n++; }
};
int main() {
  Buf buf{0, 0};
  Writer w(buf);
  w.add(3);
  buf.n = 7;
  w.add(4);
  return buf.n == 8 ? 0 : 1;
}
