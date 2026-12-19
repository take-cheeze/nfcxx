// Constructors that bind reference members, and a copy constructor of pointer members, have inferred summaries: the
// whole program is checked (docs/notes/pathb-borrowck.md, "Pointer members").
struct Buf { int n; int sum; };
struct Writer {
  Buf &b;
  Writer(Buf &x) : b(x) {}
  void add(int v) { b.sum += v; b.n++; }
};
struct It {
  int *cur;
  int *last;
  It() : cur(nullptr), last(nullptr) {}
  It(const It &o) : cur(o.cur), last(o.last) {}
};
int main() {
  Buf buf{0, 0};
  Writer w(buf);
  w.add(3);
  w.add(4);
  int xs[2] = {5, 6};
  It a;
  a.cur = xs;
  a.last = xs + 2;
  It b(a);
  int s = 0;
  while (b.cur != b.last) { s += *b.cur; b.cur++; }
  return buf.sum == 7 && buf.n == 2 && s == 11 ? 0 : 1;
}
