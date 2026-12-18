// EXIT: 0
// Guards hold a shared loan on the mutex: a recursive_mutex locked twice, two shared_locks, two deferred unique_locks, a new guard while a unique_lock is
// unlocked, and a mutex passed by reference while a guard lives are all legal.
#include <mutex>
#include <shared_mutex>
static void work(std::mutex &m, int &x) {
  std::lock_guard<std::mutex> g(m);
  ++x;
}
int main() {
  std::recursive_mutex rm;
  std::shared_mutex sm;
  std::mutex m, m2;
  int x = 0;
  {
    std::lock_guard<std::recursive_mutex> a(rm);
    std::lock_guard<std::recursive_mutex> b(rm);
  }
  {
    std::shared_lock<std::shared_mutex> a(sm);
    std::shared_lock<std::shared_mutex> b(sm);
  }
  {
    std::unique_lock<std::mutex> a(m2, std::defer_lock);
    std::unique_lock<std::mutex> b(m2, std::defer_lock);
  }
  {
    std::unique_lock<std::mutex> u(m);
    ++x;
    u.unlock();
    work(m, x);
    u.lock();
  }
  return x - 2;
}
