// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A closure over this returned by value from a member function: refused (the object may be on the heap or freed while the closure lives).
struct C {
  int v = 1;
  auto make() { return [this]() { return v; }; }
};
template <class F> static int callit(F f) { return f(); }
static int use() {
  C c;
  return callit(c.make());
}
int main() { return use(); }
