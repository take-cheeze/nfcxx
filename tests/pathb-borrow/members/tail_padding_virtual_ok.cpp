// The same with a virtual base class, the shape of nfcast::nix::Expr and ExprVar: sizeof(Expr) is 16 (a vptr and a
// 4-byte position), and ExprVar::name is at offset 12, in Expr's tail padding.
// EXIT: 0
// ALL: 0
struct Expr {
  unsigned pos;
  Expr() : pos(1) {}
  virtual ~Expr() {}
  virtual unsigned kind() const { return 0; }
  unsigned where() const { return pos; }
  void move(unsigned p) { pos = p; }
};
struct ExprVar : Expr {
  unsigned name;
  ExprVar(unsigned n) : name(n) {}
  unsigned kind() const override { return 1; }
  unsigned sum() const { return name + pos; }
};
unsigned held(ExprVar &v) {
  const unsigned &r = v.name;
  v.move(5);
  return r + v.where();
}
unsigned read(const ExprVar *v) { return v->name; }
int main() {
  ExprVar v(2);
  return (int)(held(v) + v.sum() + read(&v)) - 7 - 7 - 2;
}
