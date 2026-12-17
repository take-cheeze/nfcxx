// EXIT: 0
// The aliasing constructor with external memory: a member of the owner's managed object, a global.
#include <memory>
#include <utility>
struct S { int a; };
static int gl = 1;
static int f() {
  std::shared_ptr<S> o(new S{1});
  std::shared_ptr<int> p(o, &o->a);
  std::shared_ptr<int> q(std::move(o), &gl);
  return *p + *q;
}
int main() { return f(); }
