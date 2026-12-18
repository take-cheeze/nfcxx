// EXIT: 3
// DIAG: refused: returned alias requires a known source place
// std::lock_guard on a mutex that ended (reached through a pointer the checker has no place for): the constructor is refused, not accepted.
#include <mutex>
static int f() {
  std::mutex *p;
  {
    std::mutex m;
    p = &m;
  }
  std::lock_guard<std::mutex> lk(*p);
  return 0;
}
int main() { return f(); }
