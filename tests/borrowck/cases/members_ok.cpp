// Reference members and an [[nfcxx::external]] field: every function is checked, none refused.
struct Obj { int v; };
struct Val {
  unsigned char t;
  union { long i; [[nfcxx::external]] Obj *o; };
  int get() const { return t ? o->v : (int)i; }
};
struct Sum { int n; int total; };
struct Reader {
  const Sum &s;
  int p;
  bool done() const { return p >= s.n; }
  int next() { return ++p; }
};
struct Adder {
  Sum &s;
  void add(int v) { s.total += v; }
};
int main() {
  Sum sum = {4, 0};
  Reader r = {sum, 0};
  Adder a = {sum};
  while (!r.done()) a.add(r.next());
  Val v;
  v.t = 1;
  v.o = new Obj{sum.total};
  int got = v.get();
  delete v.o;
  return got == 10 ? 0 : 1;
}
