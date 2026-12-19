// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// The same through operator* and operator->.
#include <memory>
static int *f() {
  std::shared_ptr<int> o(new int(1));
  int x = 3;
  std::shared_ptr<int> p(o, &x);
  return &*p;
}
struct S { int a; };
static int *h() {
  std::shared_ptr<S> o(new S{1});
  S s{2};
  std::shared_ptr<S> p(o, &s);
  return &p.operator->()->a;
}
int main() { return *f() + *h(); }
