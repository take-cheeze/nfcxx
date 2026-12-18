// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// The same with a unique_ptr that is reset while the closure lives.
#include <memory>
struct A {
  int v = 7;
  auto mk() { return [this] { return v; }; }
};
int main() {
  std::unique_ptr<A> p(new A);
  auto f = p->mk();
  p.reset();
  return f();
}
