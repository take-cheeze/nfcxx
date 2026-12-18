// EXIT: 3
// DIAG: refused: returned alias requires a known source place
// std::unique_lock on a mutex that ended (reached through a pointer): refused.
#include <mutex>
static int f() {
  std::mutex *p;
  {
    std::mutex m;
    p = &m;
  }
  std::unique_lock<std::mutex> lk(*p);
  return 0;
}
int main() { return f(); }
