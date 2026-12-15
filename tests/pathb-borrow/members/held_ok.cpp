// Methods reach what their object's reference members refer to: each gets a summary that names the members it reads
// ((held 0 0 read)) or writes ((held 0 0 write)), and each call checks that access through the pointer the member holds.
// EXIT: 0
// DIAG: (held 0 0 read)
// ALL: 0
struct Buf { int n; int sum; };
struct Reader {
  const Buf &b;
  int p;
  bool eof() const { return p >= b.n; }
  int peek() const { return eof() ? -1 : p + 1; }
  int next() { int v = peek(); p++; return v; }
};
struct Writer {
  Buf &b;
  void add(int v) { b.sum += v; }
};
int main() {
  Buf buf = {4, 0};
  Reader r = {buf, 0};
  Writer w = {buf};
  while (!r.eof()) w.add(r.next());
  return buf.sum == 10 ? 0 : 1;
}
