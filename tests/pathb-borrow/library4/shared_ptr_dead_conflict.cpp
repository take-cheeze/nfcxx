// EXIT: 1
// DIAG: use-after-scope
// reset() takes the shared_ptr exclusively, and a pointer to a shared_ptr that ended with its scope is dead.
#include <memory>
static int f() {
  std::shared_ptr<int> *q;
  {
    std::shared_ptr<int> s(new int(1));
    q = &s;
  }
  q->reset();
  return 0;
}
int main() { return f(); }
