// Methods, constructors (which must give every member a value), copies and returned references to members.
class Counter {
  int n;
  int hits;
public:
  Counter(int s) : n(s), hits(0) {}
  void add(int k) { n += k; hits++; }
  int get() const { return n + hits; }
  int &ref() { return n; }
};
int run(int a) {
  Counter c(3);
  c.add(a);
  c.ref() += 1;
  Counter d = c;
  d.add(1);
  return c.get() * 100 + d.get();
}
struct V {
  int x, y;
  int dot(const V &o) const { return x * o.x + y * o.y; }
  void scale(int k) { x *= k; y *= k; }
};
int dots(int a) {
  V v{a, 2};
  V w{3, 4};
  v.scale(2);
  return v.dot(w) + v.dot(v);
}
