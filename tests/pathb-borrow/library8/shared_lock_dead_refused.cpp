// EXIT: 3
// DIAG: refused: returned alias requires a known source place
// std::shared_lock on a shared_mutex that ended (reached through a pointer): refused.
#include <shared_mutex>
static int f() {
  std::shared_mutex *p;
  {
    std::shared_mutex m;
    p = &m;
  }
  std::shared_lock<std::shared_mutex> lk(*p);
  return 0;
}
int main() { return f(); }
