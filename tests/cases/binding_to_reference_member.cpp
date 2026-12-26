// PATHB-ONLY: a structured binding is not the complete object
// EXPECT: 0
// NFCXX-FLAGS: -std=c++17
// The name of a structured binding may be bound to a reference member: the object is of any derived class, so its virtual calls are dispatched
struct node { virtual int type() const { return 1; } virtual int *as() = 0; };
struct leaf : node { int v = 3; int type() const override { return 7; } int *as() override { return &v; } };
struct item { const int first; node &second; };
struct iter { node *n; item operator*() const { return {1, *n}; } bool operator!=(const iter &o) const { return n != o.n; } iter &operator++() { n = nullptr; return *this; } };
struct table { leaf l; iter begin() { return {&l}; } iter end() { return {nullptr}; } };
int main() {
  table t;
  int bad = 0;
  for (auto [k, v] : t) { *v.as() += k; bad += v.type() != 7; }
  for (auto &&[k, v] : t) bad += (&v)->type() != 7 || *v.as() != 4;
  item i{2, t.l};
  const auto &[k, v] = i;
  return bad + (v.type() != 7);
}
