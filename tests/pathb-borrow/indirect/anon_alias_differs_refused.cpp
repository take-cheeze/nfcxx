// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// One override returns the pointer it is given, the other returns null: their summaries differ (a result that borrows from the
// argument, a result that does not), so the join is refused. Taking the harmless one would accept the dangling read in `bad`.
namespace {
struct Pick {
  virtual int *pick(int *q) = 0;
  virtual ~Pick() {}
};
struct Same final : Pick {
  int *pick(int *q) override { return q; }
};
struct None final : Pick {
  int *pick(int *) override { return nullptr; }
};
}  // namespace
int bad(Pick *s) {
  int *r;
  {
    int x = 5;
    r = s->pick(&x);
  }
  return r ? *r : 0;
}
[[nfcxx::unchecked]] int main() {
  Same a;
  None b;
  return bad(&a) + bad(&b);
}
