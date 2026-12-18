// EXIT: 0
// The overrides differ in what they do to the receiver (one reads a member, one writes it): the call is the join, a write.
namespace {
struct Counter {
  int n = 0;
  virtual int bump(int k) = 0;
  virtual ~Counter() {}
};
struct Peek final : Counter {
  int bump(int k) override { return n + k; }
};
struct Inc final : Counter {
  int bump(int k) override { n += k; return n; }
};
}  // namespace
int use(Counter *c) { return c->bump(1); }
[[nfcxx::unchecked]] int main() {
  Inc i;
  Peek p;
  return use(&i) + use(&p) == 1 ? 0 : 1;
}
