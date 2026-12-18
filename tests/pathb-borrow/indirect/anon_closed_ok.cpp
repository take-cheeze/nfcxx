// EXIT: 0
// A class of an anonymous namespace is closed: every class derived from it is in this translation unit, so a virtual call
// reaches one of their vtable entries (here the two overrides, which have the same effects).
namespace {
struct Shape {
  int n = 0;
  virtual int area(int k) = 0;
  virtual ~Shape() {}
};
struct Sq final : Shape {
  int area(int k) override { return k * k + n; }
};
struct Tri final : Shape {
  int area(int k) override { return k * 2 + n; }
};
}  // namespace
int total(Shape *s) { return s->area(3) + s->area(4); }
[[nfcxx::unchecked]] int main() {
  Sq a;
  Tri b;
  return total(&a) + total(&b) == 0 ? 1 : 0;
}
