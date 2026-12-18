// EXIT: 0
// condition_variable::wait with a unique_lock built from a mutex (its pointer is the mutex's place). That the lock is owned is not tracked (known gap).
#include <condition_variable>
#include <mutex>
static std::mutex g_m;
static std::condition_variable g_cv;
int main() {
  std::unique_lock<std::mutex> lk(g_m);
  g_cv.notify_all();
  if (false) g_cv.wait(lk);
  return 0;
}
