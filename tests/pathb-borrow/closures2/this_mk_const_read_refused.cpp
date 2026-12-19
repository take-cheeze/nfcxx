// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A closure returned by value from a member function is refused (no loan can state that it only reads), so a const read next to it is not a loan-conflict error.
struct A {
  int v = 7;
  auto mk() { return [this] { return v; }; }
  int get() const { return v; }
};
int main() {
  A a;
  auto f = a.mk();
  return a.get() + f();
}
