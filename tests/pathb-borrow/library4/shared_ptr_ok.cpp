// EXIT: 0
// std::shared_ptr built from a new expression, copied, read through get(), operator*, operator-> and use_count(), reset and destroyed:
// the control block is heap memory (the count operations take it as `heap`), and the managed object is external memory.
#include <memory>
struct Pair { int a; int b; };
static int use(const std::shared_ptr<Pair> &p) { return p->a + (*p).b; }
static int f() {
  std::shared_ptr<int> a(new int(3));
  std::shared_ptr<int> b = a;
  int n = *a + *b + (int)a.use_count() + (b ? 1 : 0);
  b.reset();
  std::shared_ptr<Pair> c(new Pair{1, 2});
  n += use(c) + c.get()->a;
  return n;
}
int main() { return f() > 100 ? 1 : 0; }
