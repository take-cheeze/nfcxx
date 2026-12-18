// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A closure over this returned by value from a member function and called in the frame that owns the object.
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
