// EXIT: 1
// DIAG: inactive-loan
// The closed class has one concrete override, so the virtual call is the direct call of it, with its summary (the result
// borrows from the argument): the read after the block is a use of a dead local.
namespace {
struct Pick {
  virtual int *pick(int *q) = 0;
  virtual ~Pick() {}
};
struct Same final : Pick {
  int *pick(int *q) override { return q; }
};
}  // namespace
int bad(Pick *s) {
  int *r;
  {
    int x = 5;
    r = s->pick(&x);
  }
  return *r;
}
[[nfcxx::unchecked]] int main() {
  Same a;
  return bad(&a);
}
